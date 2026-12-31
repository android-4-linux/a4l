# SPDX-License-Identifier: Apache-2.0
# Provenance: original a4l test harness; tests/fixtures/app_service/Main.java. No GPL-3.0
# sources.
#
# The app's own Services. A fixture app binds, starts and stops Services it declares, and a4l
# runs them in the app's process: a local Binder the client calls directly, a Messenger bound by
# action and package, stopSelfResult with two starts, a binding without BIND_AUTO_CREATE that
# connects once the Service is started, and a foreground Service. Another app's service, an
# intent with no component or package, and an undeclared class are not found. Last, the system
# services a Service's setup reads are there: UsageStatsManager, ShortcutManager, AppWidgetManager,
# a notification channel read back, a media session's playback info, MediaRouter, and SearchManager. Then what
# libraries ask before they schedule work: PackageManager finds the app's own services and
# receivers by class and by action, and its own activities by class and by its own scheme,
# Settings.Secure.ANDROID_ID has a value, and a JobInfo that
# needs a network builds and is accepted. The fixture logs a "SERVICE:" line per case and
# "SERVICE: PASS" at the end.
#
# Needs a host ART build (ACL_ART_HOME), the AOSP toolchain, a render node and a Wayland
# compositor: the main looper runs under the GPU present path (--present, ACL_PRESENT_GPU). It
# starts a headless Weston on its own socket unless
# ACL_TEST_WAYLAND_DISPLAY names one. Exits 77 (skip) where any of these is missing.
#
# Usage: run_app_service_test.py <a4l> <android.jar>
import glob
import os
import shutil
import subprocess
import sys
import tempfile
import time

SKIP = 77

PACKAGE = "com.acl.svc"
SERVICES = [
    (f"{PACKAGE}.Main$LocalService", []),
    (f"{PACKAGE}.Main$MessengerService", [f"{PACKAGE}.MESSENGER"]),
    (f"{PACKAGE}.Main$StartedService", []),
    (f"{PACKAGE}.Main$LateService", []),
    (f"{PACKAGE}.Main$MultiService", []),
    (f"{PACKAGE}.Main$ForegroundService", []),
    (f"{PACKAGE}.Main$JobLikeService", [], {"permission": "android.permission.BIND_JOB_SERVICE"}),
    (f"{PACKAGE}.Main$ContentJobService", [],
     {"permission": "android.permission.BIND_JOB_SERVICE"}),
    (f"{PACKAGE}.Main$DisabledService", [f"{PACKAGE}.OFF"], {"enabled": False}),
]
RECEIVERS = [
    (f"{PACKAGE}.Main$TickReceiver", [f"{PACKAGE}.TICK"]),
    (f"{PACKAGE}.Main$BootReceiver", ["android.intent.action.LOCKED_BOOT_COMPLETED",
                                       "android.intent.action.BOOT_COMPLETED"]),
]

CHECKS = [
    "SERVICE: launch order acsCrR",
    "SERVICE: per intent binds=2 a!=b=true a==a2=true",
    "SERVICE: per intent unbinds after one=0 all=2 x:a,x:b destroyed=1",
    "SERVICE: manifest receiver got TICK,-",
    "SERVICE: alarms got ",
    "SERVICE: permission info android camera=1 internet=0 unknown throws=true",
    "SERVICE: stable display size set",
    "SERVICE: boot broadcasts LOCKED_BOOT_COMPLETED,BOOT_COMPLETED",
    "SERVICE: device protected dir same=true",
    "SERVICE: http legacy as the runtime has it",
    "SERVICE: serial unknown",
    "SERVICE: device policy owner app=false admins=[] keyguard=0",
    "SERVICE: subscriptions 0",
    "SERVICE: application attached=true",
    "SERVICE: system resources sized=true",
    "SERVICE: bitmap pixel set=true",
    "SERVICE: bitmap copied through buffers=true",
    "SERVICE: extract alpha ALPHA_8 8x8 alpha 128/0 blurred larger true offset negative true"
    " spread true",
    "SERVICE: gray png as mask ALPHA_8 2x1 alpha 64/192 plain ARGB_8888 ff404040",
    "SERVICE: mask filter blurred=true",
    "SERVICE: accounts stored=true token dropped=true removed=true",
    "SERVICE: absent property not found=true legacy storage=",
    "SERVICE: store queries libraries=true modules=0 absent=true staged=0 metric=true",
    "SERVICE: power and fonts location mode=0 font=null fast=true",
    "SERVICE: package uid consistent=true",
    "SERVICE: image file decoded=true junk refused=true",
    "SERVICE: base context chain ends=true",
    "SERVICE: media and obb dirs, display context=true",
    "SERVICE: wifi link true -1/-1/-1 standard 0 security -1 scan 0/0/0",
    "SERVICE: features follow the host: wifi true bluetooth true le true nfc false none false",
    "SERVICE: color matrix filtered=true",
    "SERVICE: memory info sane=true",
    "SERVICE: link properties consistent=true",
    f"SERVICE: process name {PACKAGE} application {PACKAGE}",
    "SERVICE: native libs extracted=true",
    "SERVICE: input methods 0/0/0",
    "SERVICE: proc file parsed=true",
    f"SERVICE: pending intent {PACKAGE} uid true broadcast true/false immutable true"
    " activity true/false immutable false",
    "SERVICE: native heap sane=true",
    "SERVICE: process memory total=true ordered=true gone=0",
    "SERVICE: network requested=true",
    "SERVICE: sweep gradient drawn=true",
    "SERVICE: context calls locked=false enforced=true",
    "SERVICE: telephony callback registered=true",
    "SERVICE: location service enabled=true gps=true providers=true gnss=true",
    "SERVICE: vibrator manager ids=0 has=false same=true",
    "SERVICE: process natives cpu=true signal=true",
    "SERVICE: software layer limit=true",
    "SERVICE: network callback link=true wifi info=true ip=true",
    "SERVICE: dns resolver answered=true loopback=true rcode=0 raw=1",
    "SERVICE: paint long color srgb=ff336699 wide red=true",
    "SERVICE: camera z -8.0 turned 0.500/1.000/0.00150 canvas true facing -0.500 restored true",
    "SERVICE: compose shader blended=true",
    "SERVICE: animators enabled=true scale=1.0",
    "SERVICE: points and lines drawn=true",
    "SERVICE: canvas paint layer skew ring=true",
    "SERVICE: refused other=false implicit=false/null undeclared=false",
    "SERVICE: local connected .Main$LocalService add=5",
    "SERVICE: local after unbind created=1 unbound=1 destroyed=1",
    "SERVICE: messenger reply 21",
    "SERVICE: started ids=1,2 stopped=false,true destroyed=1",
    "SERVICE: late connected before=false after=true",
    "SERVICE: late stopped=true destroyed=1",
    "SERVICE: foreground ran=true destroyed=1",
    "SERVICE: roles available=false held=false sms=null",
    "SERVICE: absent services dialer=null call=false locales=0/true cameras=true same=true",
    "SERVICE: binder stability set",
    "SERVICE: system usage=10 shortcuts=0 widgets=0 channel=4/2 playback=1 router=true"
    " search=null",
    "SERVICE: components explicit=1 action=.Main$MessengerService"
    " permission=android.permission.BIND_JOB_SERVICE disabled=0/1 other=0/null"
    " receiver=.Main$TickReceiver/0 filter=unasked/true",
    "SERVICE: undeclared service not found=true declared found=true",
    "SERVICE: getReceiverInfo .Main$TickReceiver missing=true service=true"
    " process=com.acl.svc/com.acl.svc",
    "SERVICE: getPackageInfo components plain=true service=true receiver=true mixed=false"
    " disabled=1 receiversUnasked=true",
    "SERVICE: web link resolves=true",
    "SERVICE: own activities .Main$Asked exported=false app=true query=1"
    " scheme=.Main$Linked/true undeclared=0 other=0",
    "SERVICE: settings android_id=16 stable=true",
    "SERVICE: settings provisioned=1 setup complete=1",
    "SERVICE: settings location_mode=3 enabled=true",
    "SERVICE: settings screen_brightness in range=true mode=0",
    "SERVICE: settings observers 1 1 0 1",
    "SERVICE: job network=true/false specifier=null scheduled=1",
    "SERVICE: content job early=0 once=1 7,8 of com.acl.watched canceled=0",
    "SERVICE: artwork shared=3x2/ff336699/false parcel=3x2/ff336699 next=77 views=true"
    " notification=true sdk=24/33",
    "SERVICE: permissions asked twice 5/1/0 6/2/0",
    "SERVICE: dialog drawn=true while covered=0 back=true returned=srR",
    "SERVICE: result then start order=pArp drawn=true",
    "SERVICE: activity started from the application context=true",
    "SERVICE: video surface created=2 destroyed=2 while covered=true copy=told 1"
    " disconnected=true taken out=true",
    "SERVICE: window ids dialog true same true activity true other false",
    "SERVICE: overlay touch taken true/true at 0@10,12 1@10,12 above dismissed true"
    " outside taken true dismissed true beside a tooltip, a hidden dialog and a 0-wide popup"
    " taken false",
    "SERVICE: popup at 300,200 dropdown at 300,250",
    "SERVICE: start-up window metrics=true session tokens=2/true router=1/true"
    " prefs applied, at on main",
    "SERVICE: network capabilities listed=true ordinary=true",
    "SERVICE: network request made=true unknown=true asked=[12, 13, 14, 15]/[1, 3]"
    " met=true,true,false,false,false handles=true",
    "SERVICE: ordered broadcast sent first 1/one second 7/seven last 8/seven on main"
    " nobody 5/five plain=3",
    "SERVICE: launch modes singleTask made=1 told=1/true singleTop made=1 told=1"
    " all gone=true",
    "SERVICE: application context views have ids=true",
    "SERVICE: notifications permitted=true on=true importance=3",
    "SERVICE: picture 10x10 canvas sized=true drawn=ffff0000/0 copy=ffff0000"
    " again=0/ff0000ff view=ff00ff00/0",
    "SERVICE: left barrier: a message posted after it ran=true",
    "SERVICE: shown visible=true gone=false told=true top=the window",
    "SERVICE: device config=true gles2+=true memory class=true/true",
    "SERVICE: device description touch=3 keyboard=1 navigation=1 features touch=true agree=true"
    " gles last=true fingerprint=true brand=Android-4-Linux device=a4l",
    "SERVICE: time zone Asia/Tokyo 32400 property Asia/Tokyo",
    "SERVICE: time zone changed to Asia/Kolkata default Asia/Kolkata 19800 on main=true",
    "SERVICE: temp dir is the cache dir: property=true TMPDIR=true createTempFile=true",
    "SERVICE: own files: owner=true loadDex=yes",
    "SERVICE: managed: restrictions 0, ignoring battery optimizations true",
    "SERVICE: component factory made the application=true the launcher=true"
    " a started activity=true",
    "SERVICE: webview package before one is made: com.android.webview",
    "SERVICE: device density 240, the app's 240",
    "SERVICE: key info size=2048 pkcs1=true wrapped=true",
    "SERVICE: cameras described=true past the last refused=true appops=true features=true",
    "SERVICE: window focus first true lost and back true now true"
    " a listener heard the same true",
    "SERVICE: resources for application own true by info true system true"
    " unknown refused true",
    "SERVICE: location requests current=1.5,2.5 cached=1.5,2.5 intent=1.5,2.5"
    " flush=7 caps=true gnss=started,first-fix,",
    # a4l says it took a barrier away, and that no window it saw had posted it.
    "acl HostBootstrap: took away a sync barrier left on the main thread",
    "posted by no window a4l saw); 1 so far",
    "SERVICE: PASS",
    "SERVICE: keystore generators made keys=true",
]


def first(*paths):
    for pat in paths:
        for p in sorted(glob.glob(pat)):
            if os.access(p, os.X_OK):
                return p
    return None


def skip(why, out=""):
    sys.stdout.write(f"SKIP: {why}\n{out}")
    return SKIP


def start_weston(runtime_dir, log_path):
    """A headless Weston on a private socket. Returns (process, socket name) or (None, reason)."""
    name = f"a4l-service-test-{os.getpid()}"
    for exe in ("/usr/bin/weston", shutil.which("weston")):
        if not exe or not os.access(exe, os.X_OK):
            continue
        env = {k: v for k, v in os.environ.items() if k != "WAYLAND_DISPLAY"}
        with open(log_path, "wb") as log:
            proc = subprocess.Popen(
                [exe, "--backend=headless", "--renderer=gl", f"--socket={name}",
                 "--idle-time=0"],
                env=env, stdout=log, stderr=log, start_new_session=True)
        for _ in range(50):
            if os.path.exists(os.path.join(runtime_dir, name)):
                return proc, name
            if proc.poll() is not None:
                break
            time.sleep(0.1)
        proc.kill()
    return None, "no headless Weston could be started"


def main():
    if len(sys.argv) != 3:
        sys.stderr.write("usage: run_app_service_test.py <a4l> <android.jar>\n")
        return 2
    acl, android_jar = sys.argv[1], sys.argv[2]
    src_root = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
    home = os.environ.get("ACL_ART_HOME", "")
    if not home or not os.path.isdir(home):
        return skip("ACL_ART_HOME not set")
    runtime_dir = os.environ.get("XDG_RUNTIME_DIR", "")
    if not runtime_dir or not os.path.isdir(runtime_dir):
        return skip("XDG_RUNTIME_DIR not set")
    if not os.path.isfile(android_jar):
        return skip("no staged android.jar")
    root = os.path.abspath(os.environ.get("ACL_AOSP_ROOT", os.path.join(home, "..", "..", "..")))
    d8 = os.path.join(home, "bin", "d8")
    zipalign = first(os.path.join(root, "prebuilts/build-tools/linux*-x86/bin/zipalign"))
    javac = first(os.path.join(root, "prebuilts/jdk/jdk11/linux-x86/bin/javac"),
                  os.path.join(root, "prebuilts/jdk/jdk17/linux-x86/bin/javac"))
    for name, tool in (("d8", d8), ("zipalign", zipalign), ("javac", javac)):
        if not tool or not os.access(tool, os.X_OK):
            return skip(f"{name} not found")

    def run(cmd, **kw):
        subprocess.run(cmd, check=True, capture_output=True, text=True, **kw)

    fixtures = os.path.join(src_root, "tests/fixtures")
    work = tempfile.mkdtemp(prefix="a4l-service-")
    weston = None
    try:
        sys.path.insert(0, fixtures)
        from make_axml import build_axml  # noqa: E402
        app = os.path.join(work, "app")
        cls = os.path.join(work, "cls")
        dexdir = os.path.join(work, "dex")
        for d in (app, cls, dexdir):
            os.makedirs(d)
        run([javac, "--release", "8", "-cp", android_jar, "-d", cls,
             os.path.join(fixtures, "app_service/Main.java")])
        run([d8, "--min-api", "26", "--lib", android_jar, "--output", dexdir]
            + glob.glob(os.path.join(cls, "**/*.class"), recursive=True))
        run(["cp", os.path.join(dexdir, "classes.dex"), app])
        with open(os.path.join(app, "AndroidManifest.xml"), "wb") as fh:
            fh.write(build_axml(utf8=True, package=PACKAGE, launcher=f"{PACKAGE}.Main",
                                services=SERVICES, receivers=RECEIVERS,
                                permissions=["android.permission.RECEIVE_BOOT_COMPLETED",
                                             "android.permission.ACCESS_FINE_LOCATION"],
                                uses_libraries=[("org.apache.http.legacy", False)],
                                activities=[(f"{PACKAGE}.Main$Cover", None),
                                            (f"{PACKAGE}.Main$Asked", None),
                                            (f"{PACKAGE}.Main$Answered", None),
                                            (f"{PACKAGE}.Main$FromContext", None),
                                            (f"{PACKAGE}.Main$VideoScreen", None),
                                            (f"{PACKAGE}.Main$VideoCover", None),
                                            (f"{PACKAGE}.Main$Once", None,
                                             {"launchMode": 2}),
                                            (f"{PACKAGE}.Main$OnTop", None,
                                             {"launchMode": 1}),
                                            (f"{PACKAGE}.Main$Linked", None,
                                             {"exported": True, "view": "aclsvc"})],
                                application=f"{PACKAGE}.Main$App",
                                component_factory=f"{PACKAGE}.Main$Factory"))
        unaligned = os.path.join(work, "u.apk")
        apk = os.path.join(work, "app-service.apk")
        run(["zip", "-X", "-0", "-j", "-q", unaligned,
             os.path.join(app, "AndroidManifest.xml"), os.path.join(app, "classes.dex")])
        run([zipalign, "-f", "4", unaligned, apk])

        display = os.environ.get("ACL_TEST_WAYLAND_DISPLAY", "")
        if not display:
            weston, display = start_weston(runtime_dir, os.path.join(work, "weston.log"))
            if weston is None:
                return skip(display)

        # A location source that needs no daemon: the fixture asks whether location is on.
        # ACL_NET_WIRED_AS_WIFI: a host on a wired network is a Wi-Fi one to the fixture,
        # which then has a WifiInfo to ask for.
        # The host's zone, Asia/Tokyo, from a link in place of /etc/localtime, which the
        # fixture moves to another zone while it runs. TZ unset: a4l reads the host's.
        localtime = os.path.join(work, "localtime")
        os.symlink("/usr/share/zoneinfo/Asia/Tokyo", localtime)
        env = dict(os.environ, WAYLAND_DISPLAY=display, ACL_RUN_TIMEOUT="60", ACL_BIN=acl,
                   ACL_PRESENT_GPU="1", ACL_LOCATION_LATLON="1.5,2.5",
                   ACL_TZ_LOCALTIME_PATH=localtime,
                   ACL_TZ_FILE_PATH=os.path.join(work, "no-timezone"),
                   ACL_NET_WIRED_AS_WIFI="1",
                   ACL_DENSITY_DPI="240",
                   ACL_ALLOW_DEVICES="camera,location,phone-state,nearby",  # it opens each camera listed
                   XDG_CACHE_HOME=os.path.join(work, "cache"),
                   XDG_DATA_HOME=os.path.join(work, "data"))
        env.pop("TZ", None)
        p = subprocess.run([os.path.join(src_root, "tools/run-apk.sh"), apk, "--verify=off",
                            "--present"], env=env, capture_output=True, text=True, timeout=240)
        out = p.stdout + p.stderr
        if p.returncode == SKIP:
            return skip("run-apk.sh (vendored framework not built)", out[-2000:])
        for c in CHECKS:
            if c not in out:
                # What the fixture said, each case's line: the one that differs is in it,
                # however far back in the log.
                said = "\n".join(ln[ln.index("SERVICE: "):][:400] for ln in out.splitlines()
                                 if "SERVICE: " in ln)
                sys.stderr.write(f"FAIL: missing '{c}'\n{said}\n{out[-4000:]}\n")
                return 1
        # The fixture ends with Process.killProcess(myPid()): the status is the one a
        # process killed by SIGKILL has, and nothing ran after the call.
        if p.returncode != 137 or "killProcess returned" in out:
            sys.stderr.write(f"FAIL: killProcess: exit {p.returncode}\n{out[-3000:]}\n")
            return 1
        # The Wi-Fi bands are those the kernel gives this host, which the probe reads too.
        probe = os.path.join(os.path.dirname(os.path.abspath(acl)), "../svc/net/acl-net-probe")
        if os.path.exists(probe):
            host = subprocess.run([probe], capture_output=True, text=True, timeout=30).stdout
            has = {b: f"{b} GHz     : yes" in host for b in (5, 6)}
            want = "SERVICE: wifi bands 5 GHz={} 6 GHz={}".format(
                *("true" if has[b] else "false" for b in (5, 6)))
            if want not in out:
                line = [ln for ln in out.splitlines() if "wifi bands" in ln]
                sys.stderr.write(f"FAIL: missing '{want}'; got {line}\n")
                return 1
        # The data directory is in the data directory this run was given.
        where = ("SERVICE: data directory measured=true at "
                 + os.path.join(work, "data", "a4l", "android-data"))
        if where not in out:
            line = [ln for ln in out.splitlines() if "data directory" in ln]
            sys.stderr.write(f"FAIL: missing '{where}'; got {line}\n")
            return 1
    except subprocess.CalledProcessError as e:
        sys.stderr.write(f"FAIL: build step: {e.cmd}\n{e.stderr}\n")
        return 1
    finally:
        if weston is not None:
            # SIGTERM, so Weston removes its socket and lock file.
            weston.terminate()
            try:
                weston.wait(timeout=10)
            except subprocess.TimeoutExpired:
                weston.kill()
                weston.wait()
        shutil.rmtree(work, ignore_errors=True)

    sys.stdout.write("OK: the app's own Services ran in its process: bound, started, stopped, "
                     "and the ones that are not its own refused\n")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
