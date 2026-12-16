# Test-only: answers like Roblox's public APIs, shaped as the real ones answered
# on 2026-12-03, echoing what it was sent. Usage: cert key port.
import json
import re
import ssl
import sys
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import parse_qs, urlsplit


def ids(query, name):
    return [int(part) for part in query[name][0].split(",")]


def get(host, path, query):
    if host == "users.roblox.com" and (m := re.fullmatch(r"/v1/users/(\d+)", path)):
        user = int(m[1])
        return {"id": user, "name": f"user{user}", "displayName": f"User {user}",
                "description": "", "created": "2006-02-27T21:06:40.3Z",
                "isBanned": False, "hasVerifiedBadge": False}
    if host == "friends.roblox.com" and re.fullmatch(r"/v1/users/\d+/friends/count", path):
        return {"count": int(path.split("/")[3]) % 1000}
    if host == "games.roblox.com" and path == "/v1/games":
        return {"data": [{"id": u, "rootPlaceId": u * 10, "name": f"Game {u}",
                          "creator": {"id": 1, "name": "Roblox", "type": "User"},
                          "playing": 3, "visits": 100} for u in ids(query, "universeIds")]}
    if host == "games.roblox.com" and re.fullmatch(r"/v1/games/\d+/servers/Public", path):
        first = "cursor" not in query
        return {"previousPageCursor": None, "nextPageCursor": "page2" if first else None,
                "data": [{"id": "job-a" if first else "job-b", "maxPlayers": 15,
                          "playing": 8, "playerTokens": [], "players": [],
                          "fps": 60.232128, "ping": 177}]}
    if host == "thumbnails.roblox.com" and path in ("/v1/users/avatar-headshot",
                                                    "/v1/places/gameicons"):
        key = "userIds" if "users" in path else "placeIds"
        size = query["size"][0]
        return {"data": [{"targetId": t, "state": "Completed", "version": "TN3",
                          "imageUrl": f"https://tr.rbxcdn.com/{t}/{size}/{query['format'][0]}"}
                         for t in ids(query, key)]}
    if host == "groups.roblox.com" and re.fullmatch(r"/v2/users/\d+/groups/roles", path):
        return {"data": [{"group": {"id": 7, "name": "Roblox", "memberCount": 9},
                          "role": {"id": 1, "name": "Member", "rank": 1}}]}
    if host == "groups.roblox.com" and (m := re.fullmatch(r"/v1/groups/(\d+)", path)) \
            and m[1] != "404":
        return {"id": int(m[1]), "name": f"Group {m[1]}", "memberCount": 9}
    return None


def post(host, path, body):
    if host == "users.roblox.com" and path == "/v1/usernames/users":
        return {"data": [{"requestedUsername": name, "id": 100 + i, "name": name.lower(),
                          "displayName": name, "hasVerifiedBadge": False}
                         for i, name in enumerate(body["usernames"])]}
    if host == "presence.roblox.com" and path == "/v1/presence/users":
        return {"userPresences": [{"userPresenceType": u % 5, "lastLocation": "Website",
                                   "placeId": 1818 if u % 5 == 2 else None,
                                   "rootPlaceId": None, "gameId": None,
                                   "universeId": 13058 if u % 5 == 2 else None,
                                   "userId": u} for u in body["userIds"]]}
    return None


class Handler(BaseHTTPRequestHandler):
    def answer(self, reply):
        status = 200 if reply is not None else 404
        if reply is None:
            reply = {"errors": [{"code": 0, "message": "NotFound"}]}
        data = json.dumps(reply).encode()
        self.send_response(status)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def do_GET(self):
        url = urlsplit(self.path)
        host = self.headers["Host"].split(":")[0]
        self.answer(get(host, url.path, parse_qs(url.query)))

    def do_POST(self):
        host = self.headers["Host"].split(":")[0]
        length = int(self.headers.get("Content-Length", 0))
        body = json.loads(self.rfile.read(length) or b"{}")
        self.answer(post(host, urlsplit(self.path).path, body))

    def log_message(self, *args):
        pass


def main():
    cert, key, port = sys.argv[1], sys.argv[2], int(sys.argv[3])
    server = ThreadingHTTPServer(("127.0.0.1", port), Handler)
    context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    context.load_cert_chain(cert, key)
    server.socket = context.wrap_socket(server.socket, server_side=True)
    server.serve_forever()


main()
