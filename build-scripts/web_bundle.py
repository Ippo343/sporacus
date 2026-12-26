"""The web app as it is served: web/index.html with its style sheet and scripts inlined, gzipped.
Used by embed_web.py for the firmware and by the development server."""

import gzip
import hashlib
import os
import re

STYLE = re.compile(r'<link rel="stylesheet" href="([^"]+)">\n?')
SCRIPT = re.compile(r'<script src="([^"]+)" defer></script>\n?')
# What would still be fetched.
LOCAL = re.compile(r"""\b(?:src|href)\s*=\s*(?!["']?(?:data:|#))""", re.IGNORECASE)


def _read(folder, name):
    # Line ends as in the repository, whatever the checkout made of them.
    with open(os.path.join(folder, name), "rb") as file:
        return file.read().replace(b"\r\n", b"\n").decode("utf-8-sig")


def _inline(folder, tag, names):
    parts = []
    for name in names:
        text = _read(folder, name)
        # "<!--" can keep the closing tag from closing.
        for bad in ("</" + tag, "<!--"):
            if bad in text.lower():
                raise ValueError("%s: contains %s" % (name, bad))
        parts.append("<%s>\n%s</%s>\n" % (tag, text, tag))
    return "".join(parts)


def page(folder):
    shell = _read(folder, "index.html")
    styles, scripts = STYLE.findall(shell), SCRIPT.findall(shell)
    shell = SCRIPT.sub("", STYLE.sub("", shell))
    if LOCAL.search(shell):
        raise ValueError("index.html: a src or href that is not inlined")
    if shell.count("</head>") != 1 or shell.count("</body>") != 1:
        raise ValueError("index.html: needs one </head> and one </body>")
    # Scripts at the end of the body run when `defer` ran them: after the page is there.
    shell = shell.replace("</head>", _inline(folder, "style", styles) + "</head>")
    return shell.replace("</body>", _inline(folder, "script", scripts) + "</body>")


def build(folder):
    """The gzipped page and its ETag."""
    data = gzip.compress(page(folder).encode("utf-8"), 9, mtime=0)
    return data, '"%s"' % hashlib.sha256(data).hexdigest()[:16]
