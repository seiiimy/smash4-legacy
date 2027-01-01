"""Check the two 4Glory versions before collecting paired gameplay evidence.

Only the public release feed is contacted. No local data is sent.
"""
# SPDX-License-Identifier: GPL-3.0-or-later
import argparse
import json

import audit
import crossplay


def preflight(native, poyo):
    for value in (native, poyo):
        crossplay.version(value)
    feed = audit.strict(crossplay.release_bytes(), "4Glory release feed")
    if not isinstance(feed, dict) or type(feed.get("installerRequiresAlpha")) is not bool:
        raise ValueError("missing installer access policy")
    crossplay.require_current(feed.get("latestVersion"), feed)
    return dict(latest=feed["latestVersion"], minimum=feed["minOnlineVersion"],
                installer_requires_alpha=feed["installerRequiresAlpha"],
                native_current=native == feed["latestVersion"],
                poyo_current=poyo == feed["latestVersion"],
                gameplay_verified=False, release_authorized=False)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--native", required=True, metavar="VERSION")
    parser.add_argument("--cemu-poyo", required=True, metavar="VERSION")
    args = parser.parse_args(argv)
    try:
        result = preflight(args.native, args.cemu_poyo)
    except (ValueError, OSError, audit.Invalid):
        parser.error("invalid version, or the public 4Glory release feed is unavailable or invalid")
    print(json.dumps(result, sort_keys=True))
    return int(not (result["native_current"] and result["poyo_current"]))


if __name__ == "__main__":
    raise SystemExit(main())
