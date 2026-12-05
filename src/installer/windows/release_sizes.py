"""Port-only (the personal build): the live release's sets' sizes, for a work build's setup.

The setup downloads nothing itself: "Download it" has the installed game fetch the release live on the downloads host
(the content list its release.json names). So a work build's setup is given that release's sizes, which the page shows
and which let it offer the download; a release's setup is given its own by the release script (make_release.py
setup-sizes in the workspace, whose sums these mirror: sets_sizes and choice_entries).

  release_sizes.py --host <the downloads host>   prints the ISCC defines: /DGameBytes=N /DHdBytes=N [/DHd2xBytes=N]

release.json's signature isn't checked (Python has no Ed25519): the sizes are only shown, and the list is held to the
SHA-256 and size release.json gives it, as the game holds it.
"""

import argparse
import base64
import hashlib
import json
import re
import sys
import urllib.error
import urllib.request

RELEASE_FILE = "release.json"
LISTS_FOLDER = "lists"
GAME_SET = "game"
HD_SET = "hd"
HD2X_SET = "hd2x"
VARIANTS = "variants"
# The list's hash as release.json names it, and the largest list taken (the live one is about 1.2 MB).
LIST_HASH = re.compile(r"^[0-9a-f]{64}$")
MAX_LIST_BYTES = 64 * 1024 * 1024
MAX_RELEASE_BYTES = 1024 * 1024
FETCH_TIMEOUT_SECONDS = 60
# Cloudflare refuses Python's own user agent (403) in front of the Worker.
USER_AGENT = "MechCommander-Redux-HD-workflow"


def fetch(url: str, max_bytes: int) -> bytes:
    """The body at url, refused past max_bytes."""
    try:
        request = urllib.request.Request(url, headers={"User-Agent": USER_AGENT})
        with urllib.request.urlopen(request, timeout=FETCH_TIMEOUT_SECONDS) as response:
            body = response.read(max_bytes + 1)
    except (urllib.error.URLError, TimeoutError) as error:
        sys.exit(f"{url} couldn't be read: {error}")

    if len(body) > max_bytes:
        sys.exit(f"{url} is bigger than {max_bytes} bytes")

    return body


def entries(listed: dict, key: str, url: str) -> list[dict]:
    """The list's entries under key, each with a path, a set and a size."""
    found = listed.get(key, [])

    if not isinstance(found, list):
        sys.exit(f"{url}: '{key}' isn't a list")

    for number, entry in enumerate(found):
        if (not isinstance(entry, dict) or not isinstance(entry.get("path"), str)
                or not isinstance(entry.get("set"), str) or not isinstance(entry.get("size"), int)
                or entry["size"] < 0):
            sys.exit(f"{url}: '{key}' entry {number} has no path, set and size: {str(entry)[:200]}")

    return found


def folded(path: str) -> str:
    """The path with ASCII letters upper case, as the list's paths are told apart (make_release.py's folded)."""
    return "".join(c.upper() if "a" <= c <= "z" else c for c in path)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--host", required=True, help="the downloads host, e.g. https://<worker>.workers.dev")
    host = parser.parse_args().host.rstrip("/")

    release_url = f"{host}/{RELEASE_FILE}"
    try:
        release = json.loads(base64.b64decode(json.loads(fetch(release_url, MAX_RELEASE_BYTES))["payload"]))
        current = release["current"]
        list_hash, list_size = current["content"]["list"], current["content"]["size"]
    except (ValueError, KeyError, TypeError) as error:
        sys.exit(f"{release_url} isn't a release list with a current release's content: {error!r}")

    if not isinstance(list_hash, str) or not LIST_HASH.match(list_hash) or not isinstance(list_size, int) \
            or not 0 < list_size <= MAX_LIST_BYTES:
        sys.exit(f"{release_url}: the current content list's hash and size are wrong: {list_hash!r}, {list_size!r}")

    list_url = f"{host}/{LISTS_FOLDER}/{list_hash}.json"
    body = fetch(list_url, list_size)

    if len(body) != list_size or hashlib.sha256(body).hexdigest() != list_hash:
        sys.exit(f"{list_url} isn't the list {RELEASE_FILE} names ({len(body)} bytes, {list_size} named)")

    try:
        listed = json.loads(body)
    except ValueError as error:
        sys.exit(f"{list_url} isn't JSON: {error}")

    files = entries(listed, "files", list_url)
    sizes = {GAME_SET: 0, HD_SET: 0}

    for entry in files:
        sizes[entry["set"]] = sizes.get(entry["set"], 0) + entry["size"]

    if not sizes[GAME_SET] or not sizes[HD_SET]:
        sys.exit(f"{list_url} has no game or no HD set ({sizes})")

    defines = f"/DGameBytes={sizes[GAME_SET]} /DHdBytes={sizes[HD_SET]}"

    # The 2x set: HD's files with each variant in place of the file at its path, and the files only the 2x set has.
    if VARIANTS in listed:
        variants = {folded(entry["path"]): entry for entry in entries(listed, VARIANTS, list_url)}
        chosen = [variants.pop(folded(entry["path"]), entry) for entry in files
                  if entry["set"] in (GAME_SET, HD_SET, HD2X_SET)]
        hd2x_bytes = sum(entry["size"] for entry in chosen + list(variants.values()) if entry["set"] != GAME_SET)
        defines += f" /DHd2xBytes={hd2x_bytes}"

    print(f"Release {current.get('release')} ({current.get('version')}), list {list_hash}: {defines}", file=sys.stderr)
    print(defines)


if __name__ == "__main__":
    main()
