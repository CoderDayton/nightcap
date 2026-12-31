// Calculates the BC7 block for a solid ETC2 colour block from its few colours, in modes 1 and 3, without decoding it
// texel by texel. Ported from nightcap-mac. Include after `src`, kPartition2 and kAnchor2.

const uint kHalves = 0u;
const uint kPaint = 1u;  // T and H
const uint kPlanar = 2u;

struct Color {
    uint mode;
    // Halves: each half's four colours from darkest to brightest, then the other half's. Paint: four colours.
    // Planar: the colours at the origin, and four texels right of it and below it.
    ivec3 palette[8];
    uint low;
    bool stacked;  // the halves sit one above the other
    bool lone;     // T: the first colour stands apart from the other three
};

const ivec2 kHalfModifiers[8] =
    ivec2[](ivec2(2, 8), ivec2(5, 17), ivec2(9, 29), ivec2(13, 42), ivec2(18, 60), ivec2(24, 80), ivec2(33, 106),
            ivec2(47, 183));
const int kPaintDistances[8] = int[](3, 6, 11, 16, 23, 32, 41, 64);

ivec3 clamp8(ivec3 value) { return clamp(value, 0, 255); }

void half_palette(inout Color color, uint first, ivec3 base, uint table) {
    const ivec2 modifier = kHalfModifiers[table];
    color.palette[first] = clamp8(base - modifier.y);
    color.palette[first + 1u] = clamp8(base - modifier.x);
    color.palette[first + 2u] = clamp8(base + modifier.x);
    color.palette[first + 3u] = clamp8(base + modifier.y);
}

Color read_color(uint high, uint low) {
    Color color;
    color.low = low;
    color.stacked = (high & 1u) != 0u;
    color.mode = kHalves;
    color.lone = false;

    const ivec3 five = ivec3(high >> 27, high >> 19, high >> 11) & 31;
    const ivec3 other = five + bitfieldExtract(ivec3(high) >> ivec3(24, 16, 8), 0, 3);
    const bvec3 outside = notEqual(other & 31, other);
    const bool differential = (high & 2u) != 0u;

    if (!differential || !any(outside)) {
        ivec3 base[2];
        if (differential) {
            base[0] = five << 3 | five >> 2;
            base[1] = other << 3 | other >> 2;
        } else {
            base[0] = (ivec3(high >> 28, high >> 20, high >> 12) & 15) * 17;
            base[1] = (ivec3(high >> 24, high >> 16, high >> 8) & 15) * 17;
        }
        half_palette(color, 0u, base[0], high >> 5 & 7u);
        half_palette(color, 4u, base[1], high >> 2 & 7u);
    } else if (outside.r) {
        color.mode = kPaint;
        color.lone = true;
        const ivec3 lone = ivec3((high >> 25 & 12u) | (high >> 24 & 3u), high >> 20 & 15u, high >> 16 & 15u) * 17;
        const ivec3 base = (ivec3(high >> 12, high >> 8, high >> 4) & 15) * 17;
        const int away = kPaintDistances[(high >> 1 & 6u) | (high & 1u)];
        color.palette[0] = lone;
        color.palette[1] = clamp8(base + away);
        color.palette[2] = base;
        color.palette[3] = clamp8(base - away);
    } else if (outside.g) {
        color.mode = kPaint;
        const uvec3 first = uvec3(high >> 27 & 15u, (high >> 23 & 14u) | (high >> 20 & 1u),
                                  (high >> 16 & 8u) | (high >> 15 & 7u));
        const uvec3 second = uvec3(high >> 11, high >> 7, high >> 3) & 15u;
        const uint larger = (first.r << 8 | first.g << 4 | first.b) >= (second.r << 8 | second.g << 4 | second.b) ? 1u : 0u;
        const int away = kPaintDistances[(high & 4u) | (high & 1u) << 1 | larger];
        color.palette[0] = clamp8(ivec3(first) * 17 + away);
        color.palette[1] = clamp8(ivec3(first) * 17 - away);
        color.palette[2] = clamp8(ivec3(second) * 17 + away);
        color.palette[3] = clamp8(ivec3(second) * 17 - away);
    } else {
        color.mode = kPlanar;
        const uvec3 origin = uvec3(high >> 25 & 63u, (high >> 18 & 64u) | (high >> 17 & 63u),
                                   (high >> 11 & 32u) | (high >> 8 & 24u) | (high >> 7 & 7u));
        const uvec3 right = uvec3((high >> 1 & 62u) | (high & 1u), low >> 25 & 127u, low >> 19 & 63u);
        const uvec3 below = uvec3(low >> 13 & 63u, low >> 6 & 127u, low & 63u);
        const uvec3 up = uvec3(2, 1, 2), down = uvec3(4, 6, 4);
        color.palette[0] = ivec3(origin << up | origin >> down);
        color.palette[1] = ivec3(right << up | right >> down);
        color.palette[2] = ivec3(below << up | below >> down);
    }
    return color;
}

struct Alpha {
    int base;
    int multiplier;
    uint table;
    uvec2 codes;  // bits 47 to 32, then 31 to 0
};

Alpha read_alpha(uint high, uint low) {
    return Alpha(int(high >> 24), int(high >> 20 & 15u), high >> 16 & 15u, uvec2(high & 0xffffu, low));
}

// The base is 255 and no code, by its top bit, takes anything away.
bool is_opaque(Alpha alpha) {
    const uvec2 adds = uvec2(0x9249u, 0x24924924u);
    return (alpha.base == 255 && (alpha.multiplier == 0 || (alpha.codes & adds) == adds));
}

// The summed squares of a block that is off by about four levels a channel.
const float kCloseEnough = 800.0;

uint split_texels(uint split) { return kPartition2[split]; }
uint split_corner(uint split) { return kAnchor2[split]; }

// The split that puts the fewest texels on the wrong side.
uint closest_split(uint second) {
    uint best = 0u;
    int least = 16;
    for (uint split = 0u; split < 64u; ++split) {
        const int differ = bitCount(split_texels(split) ^ second), wrong = min(differ, 16 - differ);
        if (wrong < least) {
            least = wrong;
            best = split;
        }
    }
    return best;
}

// BC7's own weights, as a formula: exact for 4, 8 and 16 steps.
float weight(float place, float steps) { return floor(place * 64.0 / steps + 0.5) / 64.0; }

// Bit n of the low 8 goes to bit n * `apart`, which is 2, 3 or 4: the upper half moves out first, then every other pair,
// then every other bit.
uvec4 spread(uvec4 bits, uint apart) {
    const uvec3 keep = apart == 2u   ? uvec3(0x0f0fu, 0x3333u, 0x5555u)
                       : apart == 3u ? uvec3(0xf00fu, 0xc30c3u, 0x249249u)
                                     : uvec3(0xf000fu, 0x3030303u, 0x11111111u);
    const uint gap = apart - 1u;
    bits = (bits | bits << 4u * gap) & keep.x;
    bits = (bits | bits << 2u * gap) & keep.y;
    return (bits | bits << gap) & keep.z;
}

// Closes the gap that bit `at` leaves.
uvec2 without_bit(uvec2 bits, uint at) {
    const uvec2 below = at < 32u ? uvec2((1u << at) - 1u, 0u) : uvec2(~0u, (1u << (at - 32u)) - 1u);
    return (bits & below) | (uvec2(bits.x >> 1 | bits.y << 31, bits.y >> 1) & ~below);
}

// The texels' steps as BC7 stores them, `wide` bits each, from one plane of 16 texels per bit. The top bits of the first
// texel and of `corner` are zero and left out.
uvec2 stored_steps(uvec4 planes, uint wide, uint corner) {
    const uvec4 plane = uvec4(0u, 1u, 2u, 3u);
    planes = mix(uvec4(0u), planes, lessThan(plane, uvec4(wide)));
    const uvec4 first = spread(planes & 0xffu, wide) << plane, last = spread(planes >> 8 & 0xffu, wide) << plane;
    const uint first_rows = first.x | first.y | first.z | first.w, last_rows = last.x | last.y | last.z | last.w;
    uvec2 steps = wide == 4u ? uvec2(first_rows, last_rows)
                             : uvec2(first_rows | last_rows << 8u * wide, last_rows >> (32u - 8u * wide));
    if (corner != 0u) steps = without_bit(steps, corner * wide + wide - 1u);
    return without_bit(steps, wide - 1u);
}

struct Colors {
    vec3 color[8];
    uint texels[8];  // in BC7's order, along the rows
};

// A 4x4 grid of bits, from ETC2's column order to BC7's row order.
uint transposed(uint bits) {
    uint swap = (bits ^ bits >> 3) & 0x0a0au;
    bits ^= swap ^ swap << 3;
    swap = (bits ^ bits >> 6) & 0x00ccu;
    return bits ^ swap ^ swap << 6;
}

Colors colors_of(Color color) {
    const uint high = transposed(color.low >> 16), low = transposed(color.low & 0xffffu);
    const bool halves = color.mode == kHalves;
    // The two bits of each texel's place in its palette. Codes 0 to 3 of a half are its places 2, 3, 1 and 0.
    const uint place_high = halves ? ~high : high, place_low = halves ? high ^ low : low;
    const uint second = color.stacked ? 0xff00u : 0xccccu;
    Colors colors;
    for (uint i = 0u; i < 8u; ++i) {
        const uint half_texels = halves ? (i < 4u ? ~second : second) : (i < 4u ? 0xffffu : 0u);
        colors.color[i] = vec3(color.palette[i]);
        colors.texels[i] = ((i & 2u) != 0u ? place_high : ~place_high) & ((i & 1u) != 0u ? place_low : ~place_low) &
                           half_texels & 0xffffu;
    }
    return colors;
}

float brightness(vec3 color) { return color.r + color.g + color.b; }

// The brighter part of the halves' texels.
uint bright_texels(Colors colors) {
    float darkest = 765.0, brightest = 0.0;
    for (uint i = 0u; i < 8u; ++i) {
        if (colors.texels[i] == 0u) continue;
        darkest = min(darkest, brightness(colors.color[i]));
        brightest = max(brightest, brightness(colors.color[i]));
    }
    uint texels = 0u;
    for (uint i = 0u; i < 8u; ++i) {
        if (brightness(colors.color[i]) * 2.0 > darkest + brightest) texels |= colors.texels[i];
    }
    return texels;
}

// The split that leaves the fewest texels of a T or H block off its two lines.
uint paint_split(Color color, Colors colors) {
    const uvec4 texels = uvec4(colors.texels[0], colors.texels[1], colors.texels[2], colors.texels[3]);
    // Only two ways to share the colours out are tried: counting bits is slow on GPUs.
    const uvec2 shared_out = uvec2(color.lone ? texels.x : texels.x | texels.y, texels.x | texels.z);
    uint best = 0u;
    int least = 16;
    for (uint split = 0u; split < 64u; ++split) {
        const ivec2 differ = bitCount(shared_out ^ split_texels(split)), off = min(differ, 16 - differ);
        const int wrong = min(off.x, off.y);
        if (wrong < least) {
            least = wrong;
            best = split;
        }
    }
    return best;
}

// Mode 3, four steps: 7 bits a channel and one more that an end's channels share.
vec3 rounded_end(vec3 wanted) {
    const vec3 even = clamp(round(wanted * 0.5), 0.0, 127.0) * 2.0;
    const vec3 odd = clamp(round(wanted * 0.5 - 0.5), 0.0, 127.0) * 2.0 + 1.0;
    const vec3 even_off = even - wanted, odd_off = odd - wanted;
    return dot(odd_off, odd_off) < dot(even_off, even_off) ? odd : even;
}

// Mode 1, eight steps: 6 bits a channel and one more that both ends share.
vec3 rounded_end(vec3 wanted, float last) {
    const vec3 seven = clamp(round(wanted * (127.0 / 510.0) - last * 0.5), 0.0, 63.0) * 2.0 + last;
    return seven * 2.0 + floor(seven / 64.0);
}

struct Ends {
    vec3 from;
    vec3 to;
    float error;
    uvec3 planes;  // the texels' steps, a plane of 16 texels per bit
};

void round_ends(inout Ends ends, bool finer) {
    if (!finer) {
        ends.from = rounded_end(ends.from);
        ends.to = rounded_end(ends.to);
        return;
    }
    const vec3 from = rounded_end(ends.from, 0.0), to = rounded_end(ends.to, 0.0);
    const vec3 odd_from = rounded_end(ends.from, 1.0), odd_to = rounded_end(ends.to, 1.0);
    const bool odd = distance(odd_from, ends.from) + distance(odd_to, ends.to) <
                     distance(from, ends.from) + distance(to, ends.to);
    ends.from = odd ? odd_from : from;
    ends.to = odd ? odd_to : to;
}

float step_near(vec3 color, vec3 from, vec3 to, float steps) {
    const vec3 line = to - from;
    return clamp(round(dot(color - from, line) * steps / max(dot(line, line), 1e-6)), 0.0, steps);
}

// What the best ends for a choice of steps are solved from.
struct ColorSums {
    float nn, nf, ff;
    vec3 near;
    vec3 far;
};

void add(inout ColorSums sums, float uses, float far, vec3 color) {
    const float near = 1.0 - far;
    sums.nn += uses * near * near;
    sums.nf += uses * near * far;
    sums.ff += uses * far * far;
    sums.near += uses * near * color;
    sums.far += uses * far * color;
}

float determinant_of(ColorSums sums) { return sums.nn * sums.ff - sums.nf * sums.nf; }

// How much of the colours' summed squares the solved ends account for. What they leave is the rest.
float explained(ColorSums sums) {
    const float determinant = determinant_of(sums);
    if (determinant < 1e-3) {
        const vec3 sum = sums.near + sums.far;
        return dot(sum, sum) / (sums.nn + 2.0 * sums.nf + sums.ff);
    }
    return (sums.ff * dot(sums.near, sums.near) - 2.0 * sums.nf * dot(sums.near, sums.far) +
            sums.nn * dot(sums.far, sums.far)) / determinant;
}

// A line over the texels given, from the `count` colours starting at `first`. `ordered` says that they are a half's, from
// darkest to brightest: that gets mode 3, and anything else mode 1.
Ends fit_texels(Colors colors, uint texels, uint first, uint count, bool ordered) {
    const float steps = ordered ? 3.0 : 7.0;
    float uses[8];
    vec3 from = vec3(0.0), to = vec3(0.0);
    bool found = false;
    for (uint i = first; i < first + count; ++i) {
        uses[i] = float(bitCount(colors.texels[i] & texels));
        if (uses[i] == 0.0) continue;
        if (!found) from = colors.color[i];
        found = true;
        to = colors.color[i];
    }
    if (!ordered) {
        // The colour farthest from any of them, and the one farthest from that.
        for (uint i = first; i < first + count; ++i) {
            if (uses[i] != 0.0 && distance(colors.color[i], from) > distance(to, from)) to = colors.color[i];
        }
        from = to;
        for (uint i = first; i < first + count; ++i) {
            if (uses[i] != 0.0 && distance(colors.color[i], to) > distance(from, to)) from = colors.color[i];
        }
    }

    // Colours cut off at 0 or 255 no longer sit where the order says, and the nearest steps suit them better.
    ColorSums nearest = ColorSums(0.0, 0.0, 0.0, vec3(0.0), vec3(0.0)), in_order = nearest;
    for (uint i = first; i < first + count; ++i) {
        const vec3 color = colors.color[i] - from;
        add(nearest, uses[i], weight(step_near(colors.color[i], from, to, steps), steps), color);
        if (ordered) add(in_order, uses[i], weight(float(i & 3u), 3.0), color);
    }
    if (ordered && explained(in_order) > explained(nearest)) nearest = in_order;

    const float determinant = determinant_of(nearest);
    const vec3 lowest = -from, highest = 255.0 - from;
    vec3 start, end;
    if (determinant < 1e-3) {
        start = end = (nearest.near + nearest.far) / max(nearest.nn + 2.0 * nearest.nf + nearest.ff, 1.0);
    } else {
        // Where one end hits the limit of 0 or 255, the other makes up for it.
        start = clamp((nearest.near * nearest.ff - nearest.far * nearest.nf) / determinant, lowest, highest);
        end = clamp((nearest.far - start * nearest.nf) / nearest.ff, lowest, highest);
        start = clamp((nearest.near - end * nearest.nf) / nearest.nn, lowest, highest);
    }

    Ends ends = Ends(from + start, from + end, 0.0, uvec3(0u));
    round_ends(ends, !ordered);
    for (uint i = first; i < first + count; ++i) {
        const float place = step_near(colors.color[i], ends.from, ends.to, steps);
        const vec3 off = floor(mix(ends.from, ends.to, weight(place, steps)) + 0.5) - colors.color[i];
        ends.error += uses[i] * dot(off, off);
        ends.planes |= (uvec3(place) >> uvec3(0u, 1u, 2u) & 1u) * (colors.texels[i] & texels);
    }
    return ends;
}

uvec4 packed_pair(Ends lines[2], uint split, bool finer) {
    const uint second = split_texels(split), corner = split_corner(split);
    const uint dropped = finer ? 2u : 1u, bits = finer ? 6u : 7u;
    uvec3 channels = uvec3(0u);  // four ends each
    uint last = 0u;
    uvec4 planes = uvec4(0u);
    for (uint i = 0u; i < 2u; ++i) {
        const uint texels = i == 0u ? ~second & 0xffffu : second;
        uvec3 steps = lines[i].planes;
        // The corner texel's top bit is left out of the block, so a line where it's set is written the other way round.
        const bool backwards = ((finer ? steps.z : steps.y) >> (i == 0u ? 0u : corner) & 1u) != 0u;
        if (backwards) steps ^= texels;
        planes.xyz |= steps;
        const uvec3 from = uvec3(backwards ? lines[i].to : lines[i].from);
        const uvec3 to = uvec3(backwards ? lines[i].from : lines[i].to);
        channels |= (from >> dropped | to >> dropped << bits) << i * 2u * bits;
        last |= finer ? (from.r >> 1 & 1u) << i : (from.r & 1u | (to.r & 1u) << 1) << i * 2u;
    }
    const uvec2 steps = stored_steps(planes, finer ? 3u : 2u, corner);
    if (finer) {
        return uvec4(2u | split << 2 | channels.r << 8, channels.g | channels.b << 24,
                     channels.b >> 8 | last << 16 | steps.x << 18, steps.x >> 14 | steps.y << 18);
    }
    return uvec4(8u | split << 4 | channels.r << 10, channels.r >> 22 | channels.g << 6,
                 channels.g >> 26 | channels.b << 2 | last << 30, last >> 2 | steps.x << 2);
}

uvec4 fit_pair(Color color) {
    const Colors colors = colors_of(color);
    const bool halves = color.mode == kHalves;
    Ends best[2];
    float least = 1e30;
    uint split = color.stacked ? 13u : 0u;
    bool finer = false;
    // The halves themselves, then another split. T and H blocks have no halves. Written out, since a loop would index the
    // colours at run time, which GPUs are slow at.
    if (halves) {
        best[0] = fit_texels(colors, 0xffffu, 0u, 4u, true);
        best[1] = fit_texels(colors, 0xffffu, 4u, 4u, true);
        least = best[0].error + best[1].error;
    }
    if (least > kCloseEnough) {
        const uint other = halves ? closest_split(bright_texels(colors)) : paint_split(color, colors);
        Ends first_line, second_line;
        // Kept as a loop, so the GPU has one copy of the fit to fetch: a bigger shader is a slower one.
        [[dont_unroll]] for (uint side = 0u; side < 2u; ++side) {
            const uint second = split_texels(other);
            first_line = second_line;
            second_line = fit_texels(colors, side == 0u ? ~second & 0xffffu : second, 0u, 8u, false);
        }
        if (first_line.error + second_line.error < least) {
            best[0] = first_line;
            best[1] = second_line;
            split = other;
            finer = true;
        }
    }
    return packed_pair(best, split, finer);
}

uint BigEndian(uint word) {
    return word << 24 | (word & 0xff00u) << 8 | (word >> 8 & 0xff00u) | word >> 24;
}

// The block at `word`, if it is one this handles: not planar, and solid throughout.
bool FitSolid(uint word, bool has_alpha, out uvec4 bits) {
    if (has_alpha) {
        if (!is_opaque(read_alpha(BigEndian(src[word]), BigEndian(src[word + 1u])))) return false;
        word += 2u;
    }
    const Color color = read_color(BigEndian(src[word]), BigEndian(src[word + 1u]));
    if (color.mode == kPlanar) return false;
    bits = fit_pair(color);
    return true;
}
