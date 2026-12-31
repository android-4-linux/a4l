# SPDX-License-Identifier: Apache-2.0
# Provenance: original test fixture generator; AOSP androidfw ResourceTypes.h
# binary-XML chunk layout (public Apache-2.0 headers). No GPL-3.0 sources.
#
# Encode a small, known AndroidManifest.xml in Android's compiled binary-XML
# (AXML) format, for the pkg/manifest parser tests. Independent of the C++
# decoder (both follow the documented format), so it is a real cross-check.
#
# Usage: make_axml.py [--utf16] <output.axml>
import struct
import sys

# ResChunk_header.type
RES_STRING_POOL = 0x0001
RES_XML = 0x0003
RES_XML_RESOURCE_MAP = 0x0180
RES_XML_START_NS = 0x0100
RES_XML_END_NS = 0x0101
RES_XML_START_ELEM = 0x0102
RES_XML_END_ELEM = 0x0103

UTF8_FLAG = 1 << 8
TYPE_REFERENCE = 0x01
TYPE_STRING = 0x03
TYPE_INT_DEC = 0x10
TYPE_INT_BOOLEAN = 0x12
NO_ENTRY = 0xFFFFFFFF
ANDROID_URI = "http://schemas.android.com/apk/res/android"

# Framework attribute names placed first, paired with their resource ids so a
# resource-map chunk can be emitted (as real AXML does).
ATTR_NAMES = [
    ("versionCode", 0x0101021B),
    ("versionName", 0x0101021C),
    ("compileSdkVersion", 0x01010572),
    ("minSdkVersion", 0x0101020C),
    ("targetSdkVersion", 0x01010270),
    ("name", 0x01010003),
    ("label", 0x01010001),
    ("theme", 0x01010000),
    ("permission", 0x01010006),
    ("enabled", 0x0101000E),
    ("noHistory", 0x0101022D),
    ("authorities", 0x01010018),
    ("exported", 0x01010010),
    ("scheme", 0x01010027),
    ("launchMode", 0x0101001D),
    ("appComponentFactory", 0x0101057A),
    ("process", 0x01010011),
    ("targetActivity", 0x01010202),
    ("isolatedSplits", 0x0101054B),
    ("enableOnBackInvokedCallback", 0x0101066C),
]


class Pool:
    def __init__(self):
        self.strings = []
        self.index = {}
        for name, _ in ATTR_NAMES:
            self._add(name)

    def _add(self, s):
        self.index[s] = len(self.strings)
        self.strings.append(s)
        return self.index[s]

    def sid(self, s):
        if s not in self.index:
            self._add(s)
        return self.index[s]


def _len8(n):
    if n < 0x80:
        return bytes([n])
    return bytes([0x80 | (n >> 8), n & 0xFF])


def _len16(n):
    if n < 0x8000:
        return struct.pack("<H", n)
    return struct.pack("<HH", 0x8000 | (n >> 16), n & 0xFFFF)


def string_pool(pool, utf8):
    data = b""
    offsets = []
    for s in pool.strings:
        offsets.append(len(data))
        if utf8:
            b = s.encode("utf-8")
            data += _len8(len(s)) + _len8(len(b)) + b + b"\x00"
        else:
            u = s.encode("utf-16-le")
            data += _len16(len(u) // 2) + u + b"\x00\x00"
    while len(data) % 4 != 0:
        data += b"\x00"
    header_size = 28
    strings_start = header_size + 4 * len(pool.strings)
    size = strings_start + len(data)
    out = struct.pack("<HHI", RES_STRING_POOL, header_size, size)
    flags = UTF8_FLAG if utf8 else 0
    out += struct.pack("<IIIII", len(pool.strings), 0, flags, strings_start, 0)
    for off in offsets:
        out += struct.pack("<I", off)
    return out + data


def resource_map():
    ids = [rid for _, rid in ATTR_NAMES]
    out = struct.pack("<HHI", RES_XML_RESOURCE_MAP, 8, 8 + 4 * len(ids))
    for rid in ids:
        out += struct.pack("<I", rid)
    return out


def _node(node_type, ext):
    header_size = 16
    size = header_size + len(ext)
    return struct.pack("<HHIII", node_type, header_size, size, 0, NO_ENTRY) + ext


def _attribute(pool, ns_idx, name_idx, value):
    kind, v = value
    if kind == "str":
        raw = pool.sid(v)
        vtype, data = TYPE_STRING, pool.sid(v)
    elif kind == "ref":  # a resource id, as android:theme="@style/..." compiles to
        raw, vtype, data = NO_ENTRY, TYPE_REFERENCE, v & 0xFFFFFFFF
    elif kind == "bool":
        raw, vtype, data = NO_ENTRY, TYPE_INT_BOOLEAN, 0xFFFFFFFF if v else 0
    else:
        raw, vtype, data = NO_ENTRY, TYPE_INT_DEC, v & 0xFFFFFFFF
    return struct.pack("<IIIHBBI", ns_idx, name_idx, raw, 8, 0, vtype, data)


def start_elem(pool, name, attrs):
    ext = struct.pack("<IIHHHHHH", NO_ENTRY, pool.sid(name), 20, 20, len(attrs),
                      0, 0, 0)
    for a in attrs:
        ext += a
    return _node(RES_XML_START_ELEM, ext)


def end_elem(pool, name):
    return _node(RES_XML_END_ELEM, struct.pack("<II", NO_ENTRY, pool.sid(name)))


def build_axml(utf8=True, package="com.example.app", launcher=".MainActivity",
               permissions=None, services=None, launcher_theme=None, activities=None,
               receivers=None, label="Example", providers=None, application=None,
               component_factory=None, launcher_meta=None, uses_libraries=None,
               application_process=None, split=None, isolated_splits=None,
               target_sdk=33, version_code=42, application_meta=None,
               back_callbacks=None):
    pool = Pool()
    uri = lambda: pool.sid(ANDROID_URI)          # noqa: E731
    a = lambda name, val: _attribute(pool, uri(), pool.sid(name), val)  # noqa: E731
    pkg = lambda: _attribute(pool, NO_ENTRY, pool.sid("package"),  # noqa: E731
                             ("str", package))

    body = b""
    body += _node(RES_XML_START_NS,
                  struct.pack("<II", pool.sid("android"), uri()))
    manifest_attrs = [
        pkg(),
        a("versionCode", ("int", version_code)),
        a("versionName", ("str", "1.2.3")),
        a("compileSdkVersion", ("int", 33)),
    ]
    if split is not None:  # <manifest split="...">: a split APK of this name, not a base
        manifest_attrs.append(_attribute(pool, NO_ENTRY, pool.sid("split"), ("str", split)))
    if isolated_splits is not None:  # <manifest android:isolatedSplits="...">
        manifest_attrs.append(a("isolatedSplits", ("bool", isolated_splits)))
    body += start_elem(pool, "manifest", manifest_attrs)
    # <uses-permission android:name="..."/> — resolved by NAME (a4l has no resource-id
    # table); needed e.g. for android.permission.INTERNET so a WebView loads remote content.
    for perm in (permissions or []):
        body += start_elem(pool, "uses-permission", [a("name", ("str", perm))])
        body += end_elem(pool, "uses-permission")
    body += start_elem(pool, "uses-sdk", [
        a("minSdkVersion", ("int", 24)),
        a("targetSdkVersion", ("int", target_sdk)),
    ])
    body += end_elem(pool, "uses-sdk")
    app_attrs = [a("label", ("str", label))]
    if application is not None:
        app_attrs.append(a("name", ("str", application)))
    if component_factory is not None:  # <application android:appComponentFactory="...">
        app_attrs.append(a("appComponentFactory", ("str", component_factory)))
    if application_process is not None:  # <application android:process="...">
        app_attrs.append(a("process", ("str", application_process)))
    if back_callbacks is not None:
        # android:enableOnBackInvokedCallback: the app takes Back through callbacks.
        app_attrs.append(a("enableOnBackInvokedCallback", ("bool", back_callbacks)))
    body += start_elem(pool, "application", app_attrs)
    # <uses-library android:name="..." android:required="...">: (name, required) pairs.
    for name, required in (uses_libraries or []):
        body += start_elem(pool, "uses-library", [a("name", ("str", name)),
                                                  a("required", ("bool", required))])
        body += end_elem(pool, "uses-library")
    # <meta-data android:name="..." android:value="..."> directly in <application>:
    # application_meta is a list of (name, string value).
    for name, value in (application_meta or []):
        body += start_elem(pool, "meta-data", [a("name", ("str", name)),
                                               a("value", ("str", value))])
        body += end_elem(pool, "meta-data")
    if launcher is not None:
        launcher_attrs = [a("name", ("str", launcher))]
        if launcher_theme is not None:
            launcher_attrs.append(a("theme", ("ref", launcher_theme)))
        body += start_elem(pool, "activity", launcher_attrs)
        body += start_elem(pool, "intent-filter", [])
        body += start_elem(pool, "action",
                           [a("name", ("str", "android.intent.action.MAIN"))])
        body += end_elem(pool, "action")
        body += start_elem(pool, "category",
                           [a("name", ("str", "android.intent.category.LAUNCHER"))])
        body += end_elem(pool, "category")
        body += end_elem(pool, "intent-filter")
        # <meta-data android:name="..." android:value="..."> in the launcher activity:
        # launcher_meta is a list of (name, string value), e.g. NativeActivity's
        # android.app.lib_name.
        for name, value in (launcher_meta or []):
            body += start_elem(pool, "meta-data", [a("name", ("str", name)),
                                                   a("value", ("str", value))])
            body += end_elem(pool, "meta-data")
        body += end_elem(pool, "activity")
    body += start_elem(pool, "activity",
                       [a("name", ("str", "com.example.app.OtherActivity"))])
    body += end_elem(pool, "activity")
    # More <activity android:name="..." android:theme="@...">: activities is a list of
    # (class name, theme resource id or None) or (class name, theme, {...}) with any of
    # "noHistory": bool, "exported": bool, "process": name, "permission": name,
    # "launchMode": 1 for singleTop, 2 for singleTask,
    # and "view": scheme, which gives the Activity an <intent-filter> a browser can start it
    # through: VIEW, DEFAULT, BROWSABLE and <data android:scheme="...">, one for each scheme;
    # "link": [(host, port, path prefix, autoVerify), ...], an <intent-filter> of that kind for
    # each https address,
    # and "action": (action, [category, ...]), which gives it an <intent-filter> with no data.
    # "alias": class name makes it an <activity-alias> of that Activity.
    for entry in (activities or []):
        name, theme = entry[0], entry[1]
        extra = entry[2] if len(entry) > 2 else {}
        attrs = [a("name", ("str", name))]
        if theme is not None:
            attrs.append(a("theme", ("ref", theme)))
        if "noHistory" in extra:
            attrs.append(a("noHistory", ("bool", extra["noHistory"])))
        if "exported" in extra:
            attrs.append(a("exported", ("bool", extra["exported"])))
        if "process" in extra:
            attrs.append(a("process", ("str", extra["process"])))
        if "launchMode" in extra:
            attrs.append(a("launchMode", ("int", extra["launchMode"])))
        if "permission" in extra:
            attrs.append(a("permission", ("str", extra["permission"])))
        tag = "activity"
        if "alias" in extra:
            tag = "activity-alias"
            attrs.append(a("targetActivity", ("str", extra["alias"])))
        body += start_elem(pool, tag, attrs)
        if "view" in extra:
            body += start_elem(pool, "intent-filter", [])
            body += start_elem(pool, "action",
                               [a("name", ("str", "android.intent.action.VIEW"))])
            body += end_elem(pool, "action")
            for category in ("DEFAULT", "BROWSABLE"):
                body += start_elem(pool, "category", [
                    a("name", ("str", "android.intent.category." + category))])
                body += end_elem(pool, "category")
            for scheme in extra["view"].split():
                body += start_elem(pool, "data", [a("scheme", ("str", scheme))])
                body += end_elem(pool, "data")
            body += end_elem(pool, "intent-filter")
        for host, port, prefix, verify in extra.get("link", []):
            body += start_elem(pool, "intent-filter", [a("autoVerify", ("bool", verify))])
            body += start_elem(pool, "action",
                               [a("name", ("str", "android.intent.action.VIEW"))])
            body += end_elem(pool, "action")
            for category in ("DEFAULT", "BROWSABLE"):
                body += start_elem(pool, "category", [
                    a("name", ("str", "android.intent.category." + category))])
                body += end_elem(pool, "category")
            body += start_elem(pool, "data", [
                a("scheme", ("str", "https")), a("host", ("str", host)),
                a("port", ("str", str(port))), a("pathPrefix", ("str", prefix))])
            body += end_elem(pool, "data")
            body += end_elem(pool, "intent-filter")
        if "action" in extra:
            action, categories = extra["action"]
            body += start_elem(pool, "intent-filter", [])
            body += start_elem(pool, "action", [a("name", ("str", action))])
            body += end_elem(pool, "action")
            for category in categories:
                body += start_elem(pool, "category", [
                    a("name", ("str", "android.intent.category." + category))])
                body += end_elem(pool, "category")
            body += end_elem(pool, "intent-filter")
        body += end_elem(pool, tag)
    # <service android:name="..."> and <receiver android:name="..."> with an <intent-filter>
    # of its actions, if any: each list holds (class name, [action, ...]) or
    # (class name, [action, ...], {"permission": name, "enabled": bool, "exported": bool}).
    for tag, entries in (("service", services), ("receiver", receivers)):
        for entry in (entries or []):
            name, actions = entry[0], entry[1]
            extra = entry[2] if len(entry) > 2 else {}
            attrs = [a("name", ("str", name))]
            if "permission" in extra:
                attrs.append(a("permission", ("str", extra["permission"])))
            if "enabled" in extra:
                attrs.append(a("enabled", ("bool", extra["enabled"])))
            if "exported" in extra:
                attrs.append(a("exported", ("bool", extra["exported"])))
            if "process" in extra:
                attrs.append(a("process", ("str", extra["process"])))
            body += start_elem(pool, tag, attrs)
            if actions:
                # "priority": the intent filter's android:priority (receivers run highest
                # first for an ordered broadcast).
                body += start_elem(pool, "intent-filter",
                                   [a("priority", ("int", extra["priority"]))]
                                   if "priority" in extra else [])
                for action in actions:
                    body += start_elem(pool, "action", [a("name", ("str", action))])
                    body += end_elem(pool, "action")
                body += end_elem(pool, "intent-filter")
            body += end_elem(pool, tag)
    # <provider android:name="..." android:authorities="...">: (class name, authority).
    # (class name, authority) or (class name, authority, {...}) with "process": the
    # android:process it runs in (":name" for one of the app's own).
    for entry in (providers or []):
        name, authority = entry[0], entry[1]
        extra = entry[2] if len(entry) > 2 else {}
        attrs = [a("name", ("str", name)), a("authorities", ("str", authority))]
        if "process" in extra:
            attrs.append(a("process", ("str", extra["process"])))
        body += start_elem(pool, "provider", attrs)
        body += end_elem(pool, "provider")
    body += end_elem(pool, "application")
    body += end_elem(pool, "manifest")
    body += _node(RES_XML_END_NS,
                  struct.pack("<II", pool.sid("android"), uri()))

    # The string pool must be serialized after the body so every referenced
    # string has been interned; it precedes the body in the file.
    pool_bytes = string_pool(pool, utf8) + resource_map()
    payload = pool_bytes + body
    return struct.pack("<HHI", RES_XML, 8, 8 + len(payload)) + payload


def main():
    args = sys.argv[1:]
    utf8 = True
    if args and args[0] == "--utf16":
        utf8 = False
        args = args[1:]
    if len(args) != 1:
        sys.stderr.write("usage: make_axml.py [--utf16] <output.axml>\n")
        return 2
    with open(args[0], "wb") as f:
        f.write(build_axml(utf8=utf8, uses_libraries=[("org.apache.http.legacy", False),
                                                      ("com.example.lib", True)]))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
