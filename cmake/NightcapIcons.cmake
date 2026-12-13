include_guard(GLOBAL)

# Builds src/ui/icons/*.svg into one GResource and embeds it in a header,
# so the launcher's icons never come from the desktop's icon theme.
find_program(NIGHTCAP_GLIB_COMPILE_RESOURCES glib-compile-resources REQUIRED)

set(NIGHTCAP_ICON_SOURCE_DIR "${CMAKE_CURRENT_LIST_DIR}/../src/ui/icons")
file(GLOB NIGHTCAP_ICON_SVGS CONFIGURE_DEPENDS
  "${NIGHTCAP_ICON_SOURCE_DIR}/*.svg"
)
list(SORT NIGHTCAP_ICON_SVGS)

set(NIGHTCAP_ICON_GENERATED_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated/nightcap/ui")
file(MAKE_DIRECTORY "${NIGHTCAP_ICON_GENERATED_DIR}")

set(NIGHTCAP_ICON_MANIFEST_BODY "")
foreach(svg IN LISTS NIGHTCAP_ICON_SVGS)
  get_filename_component(name "${svg}" NAME)
  string(APPEND NIGHTCAP_ICON_MANIFEST_BODY
    "    <file alias=\"scalable/actions/${name}\" preprocess=\"xml-stripblanks\">${name}</file>\n"
  )
endforeach()
file(CONFIGURE OUTPUT "${NIGHTCAP_ICON_GENERATED_DIR}/nightcap_icons.gresource.xml"
  CONTENT "<?xml version=\"1.0\" encoding=\"UTF-8\"?>
<gresources>
  <gresource prefix=\"/io/github/CoderDayton/nightcap/icons\">
${NIGHTCAP_ICON_MANIFEST_BODY}  </gresource>
</gresources>
")

add_custom_command(
  OUTPUT "${NIGHTCAP_ICON_GENERATED_DIR}/nightcap_icons.gresource"
  COMMAND "${NIGHTCAP_GLIB_COMPILE_RESOURCES}"
    --sourcedir "${NIGHTCAP_ICON_SOURCE_DIR}"
    --target "${NIGHTCAP_ICON_GENERATED_DIR}/nightcap_icons.gresource"
    "${NIGHTCAP_ICON_GENERATED_DIR}/nightcap_icons.gresource.xml"
  DEPENDS ${NIGHTCAP_ICON_SVGS}
    "${NIGHTCAP_ICON_GENERATED_DIR}/nightcap_icons.gresource.xml"
  VERBATIM
)
add_custom_command(
  OUTPUT "${NIGHTCAP_ICON_GENERATED_DIR}/icon_resource_data.h"
  COMMAND "${CMAKE_COMMAND}"
    "-DINPUT=${NIGHTCAP_ICON_GENERATED_DIR}/nightcap_icons.gresource"
    "-DOUTPUT=${NIGHTCAP_ICON_GENERATED_DIR}/icon_resource_data.h"
    -P "${CMAKE_CURRENT_LIST_DIR}/NightcapEmbedResource.cmake"
  DEPENDS "${NIGHTCAP_ICON_GENERATED_DIR}/nightcap_icons.gresource"
    "${CMAKE_CURRENT_LIST_DIR}/NightcapEmbedResource.cmake"
  VERBATIM
)
add_custom_target(nightcap_icon_resource
  DEPENDS "${NIGHTCAP_ICON_GENERATED_DIR}/icon_resource_data.h"
)
