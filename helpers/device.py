"""
device.py — device profile registry + autodetection for the dual-phone pipeline.

Two phones are supported by the same step scripts:

  7841  Cisco CP-7841, MPP firmware. Exploit CVE-2023-20078 (PRT command
        injection on the web UI). armv5 static build, 264x162 grey panel.
  8845  Cisco CP-8845, SIP firmware 11.7.1.17. Exploit CVE-2021-1379 (CDP
        Port ID overflow, see helpers/cdp8845.py). armv7 build linked against
        the device sysroot, 800x480 color LCD via DispmanX.

Both end up with the same root CGI backdoor (helpers/phone.py pcmd), so
everything downstream of 00exploit.py only needs the profile for build and
device-specific quirks (screenshot method, backlight, audio).

Selection order used by the step scripts: --device flag > $PHONE_DEVICE >
autodetect().
"""

import re
import urllib.error
import urllib.request

PROFILES = {
    "7841": {
        "label": "Cisco CP-7841 (MPP firmware)",
        "exploit": "cve-2023-20078",
        "arch": "armv5",
        "build_image": "localhost/armv5-build",
        "makefile": "Makefile.phone",
        "display": (264, 162),
        "screenshot": "dumpphys",
        "audio": "phsndd",
    },
    "8845": {
        "label": "Cisco CP-8845 (SIP firmware 11.7.1.17)",
        "exploit": "cve-2021-1379",
        "arch": "armv7",
        "build_image": "localhost/armv7-build",
        "makefile": "Makefile.phone8845",
        "display": (800, 480),
        "screenshot": "screenshot-tool",
        "audio": "none",
    },
}

def detect(ip, timeout=8):
    """Fingerprint a phone by IP. Returns '7841' or '8845'.

    Both phones run the same Java Serviceability web UI on :80 (GET / 302s
    to /CGI/Java/Serviceability), so the redirect alone proves nothing —
    but the configuration page embeds the model string ("CP-8845"/"CP-7841").
    Fallback: uname through the CGI backdoor (8845 runs kernel 3.0.31).
    """
    try:
        with urllib.request.urlopen(
            "http://%s/CGI/Java/Serviceability"
            "?adapter=device.statistics.configuration" % ip, timeout=timeout
        ) as r:
            html = r.read().decode("utf-8", "replace")
        m = re.search(r"CP-(\d{4})", html)
        if m and m.group(1) in PROFILES:
            return m.group(1)
    except Exception:
        pass
    try:
        import base64 as _b64
        url = "http://%s:8080/cgi-bin/x.cgi?%s" % (
            ip, _b64.b64encode(b"uname -r").decode())
        with urllib.request.urlopen(url, timeout=timeout) as r:
            out = r.read().decode("utf-8", "replace")
        if re.search(r"3\.0\.31", out):
            return "8845"
        if out.strip():
            return "7841"
    except Exception:
        pass
    raise SystemExit("[!] cannot identify phone at %s: web UI unreachable and "
                     "no CGI backdoor — pass --device explicitly" % ip)


def resolve(name=None, ip=None):
    """Return the profile dict for `name` ('auto'/'7841'/'8845'/None)."""
    import os
    name = name or os.environ.get("PHONE_DEVICE") or "auto"
    if name == "auto":
        if not ip:
            raise SystemExit("[!] autodetect needs a phone IP (--target)")
        name = detect(ip)
    if name not in PROFILES:
        raise SystemExit("[!] unknown device '%s' (use 7841 or 8845)" % name)
    return PROFILES[name]
