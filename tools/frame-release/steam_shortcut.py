#!/usr/bin/env python3
"""Adds, finds and removes an ordinary (non-devkit) Steam shortcut on a Steam Frame.

Runs on the Frame. Steam reads its shortcuts only when it starts and writes them
back when it stops, so the files are changed with Steam stopped:

    steam_shortcut.py add NAME EXE START_DIR [--vr] [--icon PNG] [--art DIR] [--compat TOOL]
                          [--replace-devkit GAMEID] [--refresh HZ] [--eye PIXELS] [--keep-steam]
    steam_shortcut.py remove NAME            (an ordinary shortcut of that name)
    steam_shortcut.py remove-devkit GAMEID   (a devkit title registered as GAMEID)
    steam_shortcut.py appid NAME             (prints the shortcut's app id, if there)

add and the removes stop Steam (systemctl --user stop steam.service), back up and
rewrite each Steam user's config/shortcuts.vdf (and, for add with --compat, the
compatibility tool in config/config.vdf, as the devkit tool sets it), then start
Steam again; --keep-steam leaves Steam as it is (only when it is already stopped).
The app id is Steam's own for a shortcut: crc32 of the quoted exe and the name,
with the top bit set. --vr marks it a VR app (so Steam launches it into the
headset), --icon is its small icon, --art a folder of library artwork (header,
capsule, hero, logo, icon; .jpg or .png) copied into each user's config/grid under the app
id. (As VBoy Color's install-to-steam.py does on the same headset, 2026-10.)
--refresh and --eye set SteamVR's own settings for the app (preferredRefreshRate,
resolutionOverride, keyed by steam.app.<app id>): without them a new entry is
offered 72 Hz whatever the app asks for (found 2026-10-16). Set live with
SteamVR's vrcmd, or in its settings file when SteamVR is not running. When the
entry is there already as it should be, Steam is not stopped at all.
Backups go beside each file as *.takedawn-backup.

(Copied from FrameZDoom's installer, with the compat-tool fix from GOD HAND VR; on
the Frame it is run with python3 from the install folder.)
"""
import binascii
import glob
import os
import re
import shutil
import struct
import subprocess
import sys
import time

STEAM = os.path.expanduser("~/.local/share/Steam")


# ---- binary VDF (shortcuts.vdf) ----------------------------------------------

def vdf_read(data, i=0):
    out = []  # an ordered list of (key, value): a map's order is kept
    while True:
        kind = data[i]
        i += 1
        if kind == 0x08:
            return out, i
        end = data.index(b"\x00", i)
        key = data[i:end].decode("utf-8", "replace")
        i = end + 1
        if kind == 0x00:
            value, i = vdf_read(data, i)
        elif kind == 0x01:
            end = data.index(b"\x00", i)
            value = data[i:end].decode("utf-8", "replace")
            i = end + 1
        elif kind == 0x02:
            value = ("int", struct.unpack("<I", data[i:i + 4])[0])
            i += 4
        else:
            raise ValueError("unknown VDF field type %d at %d" % (kind, i - 1))
        out.append((key, value))


def vdf_write(items):
    out = bytearray()
    for key, value in items:
        k = key.encode("utf-8") + b"\x00"
        if isinstance(value, list):
            out += b"\x00" + k + vdf_write(value) + b"\x08"
        elif isinstance(value, tuple) and value[0] == "int":
            out += b"\x02" + k + struct.pack("<I", value[1] & 0xFFFFFFFF)
        else:
            out += b"\x01" + k + str(value).encode("utf-8") + b"\x00"
    return bytes(out)


def load_shortcuts(path):
    if not os.path.exists(path):
        return [("shortcuts", [])]
    data = open(path, "rb").read()
    items, _ = vdf_read(data, 0)
    return items


def save_shortcuts(path, items):
    if os.path.exists(path):
        shutil.copyfile(path, path + ".takedawn-backup")
    data = vdf_write(items) + b"\x08"
    tmp = path + ".tmp"
    open(tmp, "wb").write(data)
    os.replace(tmp, path)


def field(entry, name):
    for k, v in entry:
        if k.lower() == name.lower():
            return v
    return None


def entries(items):
    for k, v in items:
        if k.lower() == "shortcuts":
            return v
    raise ValueError("no shortcuts map")


def shortcut_appid(exe_quoted, name):
    return (binascii.crc32((exe_quoted + name).encode("utf-8")) & 0xFFFFFFFF) | 0x80000000


# ---- text VDF (config.vdf: the compatibility tool) -----------------------------

def without_mapping(text, appid):
    """config.vdf without this app id's CompatToolMapping entry. Other sections key
    blocks by app id too (Steam's own SizeOnDisk stats), so only the text between
    CompatToolMapping's braces is touched."""
    m = re.search(r'\n\t*"CompatToolMapping"\n\t*\{\n', text)
    if not m:
        return text
    depth, end = 1, m.end()
    while depth and end < len(text):
        if text[end] == "{":
            depth += 1
        elif text[end] == "}":
            depth -= 1
        end += 1
    end -= 1
    body = re.sub(r'\t*"%d"\n\t*\{\n(?:\t*"[^"]*"\t+"[^"]*"\n)*\t*\}\n' % appid, "", text[m.end():end])
    return text[:m.end()] + body + text[end:]


def set_compat(appid, tool):
    path = os.path.join(STEAM, "config/config.vdf")
    text = open(path).read()
    shutil.copyfile(path, path + ".takedawn-backup")
    text = without_mapping(text, appid)   # (replace a mapping already there for this id)
    m = re.search(r'(\n(\t*)"CompatToolMapping"\n\t*\{\n)', text)
    if not m:
        raise SystemExit("config.vdf has no CompatToolMapping")
    tabs = m.group(2) + "\t"
    block = ('%s"%d"\n%s{\n%s\t"name"\t\t"%s"\n%s\t"config"\t\t""\n%s\t"priority"\t\t"250"\n%s}\n'
             % (tabs, appid, tabs, tabs, tool, tabs, tabs, tabs))
    text = text[:m.end()] + block + text[m.end():]
    open(path + ".tmp", "w").write(text)
    os.replace(path + ".tmp", path)


def remove_compat(appid):
    path = os.path.join(STEAM, "config/config.vdf")
    text = open(path).read()
    new = without_mapping(text, appid)
    if new != text:
        shutil.copyfile(path, path + ".takedawn-backup")
        open(path + ".tmp", "w").write(new)
        os.replace(path + ".tmp", path)


# ---- Steam ---------------------------------------------------------------------

def copy_art(cfg, art, appid):
    """The library artwork, .jpg or .png as the package has it, into the user's grid
    folder under the app id; a copy of the same picture in the other kind is taken
    away, so Steam is never left showing an older one."""
    grid = os.path.join(cfg, "grid")
    os.makedirs(grid, exist_ok=True)
    for src, name in (("header", "%d"), ("capsule", "%dp"), ("hero", "%d_hero"), ("logo", "%d_logo"), ("icon", "%d_icon")):
        for ext in (".jpg", ".png"):
            if os.path.exists(os.path.join(art, src + ext)):
                shutil.copyfile(os.path.join(art, src + ext), os.path.join(grid, (name % appid) + ext))
                other = os.path.join(grid, (name % appid) + (".png" if ext == ".jpg" else ".jpg"))
                if os.path.exists(other):
                    os.remove(other)
                break


def set_steamvr(appid, refresh, eye):
    """SteamVR's per-app settings: live with vrcmd if SteamVR runs, else in its file."""
    vrcmd = "/opt/steamvr/bin/linuxarm64/vrcmd"
    key = "steam.app.%d" % appid
    done = os.path.exists(vrcmd)
    if done:
        for flag, field_, value in (("--set-settings-float", "preferredRefreshRate", refresh),
                                    ("--set-settings-int", "resolutionOverride", eye)):
            if value is None:
                continue
            r = subprocess.run([vrcmd, flag, "%s.%s" % (key, field_), str(value)], capture_output=True, text=True)
            done = done and r.returncode == 0 and ("%s.%s=" % (key, field_)) in r.stdout
    if not done:
        import json
        path = os.path.expanduser("~/.config/openvr/config/steamvr.vrsettings")
        settings = json.load(open(path)) if os.path.exists(path) else {}
        section = settings.setdefault(key, {})
        if refresh is not None:
            section["preferredRefreshRate"] = refresh
        if eye is not None:
            section["resolutionOverride"] = eye
        os.makedirs(os.path.dirname(path), exist_ok=True)
        json.dump(settings, open(path + ".tmp", "w"), indent=3)
        os.replace(path + ".tmp", path)
    print("SteamVR: %s at %s Hz, %s pixels an eye" % (key, refresh, eye))


def steam_running():
    return subprocess.run(["pgrep", "-x", "steam"], capture_output=True).returncode == 0


def stop_steam():
    if subprocess.run(["systemctl", "--user", "is-active", "-q", "steam.service"]).returncode == 0:
        subprocess.run(["systemctl", "--user", "stop", "steam.service"], check=True)
    else:
        subprocess.run(["steam", "-shutdown"], capture_output=True)
    for _ in range(60):
        if not steam_running():
            return True
        time.sleep(1)
    return False


def start_steam(was_service):
    if was_service:
        subprocess.run(["systemctl", "--user", "start", "steam.service"], check=True)
        print("Steam started again.")
    else:
        print("Start Steam again to see the change.")


def user_files():
    return sorted(glob.glob(os.path.join(STEAM, "userdata/*/config")))


def main(argv):
    if len(argv) < 3:
        print(__doc__)
        return 2
    cmd, name = argv[1], argv[2]
    keep = "--keep-steam" in argv
    def opt(flag):
        return argv[argv.index(flag) + 1] if flag in argv else None
    compat, icon, art, vr = opt("--compat"), opt("--icon") or "", opt("--art"), "--vr" in argv
    replace = opt("--replace-devkit")   # (add: a devkit title this one takes the place of, taken out in the same pass)
    refresh = int(opt("--refresh")) if opt("--refresh") else None
    eye = int(opt("--eye")) if opt("--eye") else None

    if cmd == "add":
        # (there already as it should be, with nothing to replace: no need to stop Steam)
        exe, start_dir = argv[3], argv[4]
        appid = shortcut_appid('"%s"' % exe, name)
        current = True
        for cfg in user_files():
            found = False
            for _, e in entries(load_shortcuts(os.path.join(cfg, "shortcuts.vdf"))):
                devkit = (field(e, "Devkit") or ("int", 0))[1]
                if replace is not None and devkit and (field(e, "DevkitGameID") or "") == replace:
                    current = False
                if (field(e, "appid") or ("int", 0))[1] == appid and (field(e, "AppName") or "") == name and \
                        (field(e, "OpenVR") or ("int", 0))[1] == (1 if vr else 0) and (field(e, "icon") or "") == icon:
                    found = True
            current = current and found
        if current and user_files():
            for cfg in user_files():
                if art:
                    copy_art(cfg, art, appid)
            if refresh is not None or eye is not None:
                set_steamvr(appid, refresh, eye)
            print("%s is in the Steam library already (app id %d); its artwork is up to date" % (name, appid))
            return 0

    if cmd == "appid":
        for cfg in user_files():
            for _, e in entries(load_shortcuts(os.path.join(cfg, "shortcuts.vdf"))):
                if (field(e, "AppName") or "") == name and not (field(e, "Devkit") or ("int", 0))[1]:
                    print(field(e, "appid")[1])
                    return 0
        return 1

    if cmd not in ("add", "remove", "remove-devkit"):
        print(__doc__)
        return 2
    was_service = subprocess.run(["systemctl", "--user", "is-active", "-q", "steam.service"]).returncode == 0
    if steam_running():
        if keep:
            raise SystemExit("Steam is running: it must be stopped to change its shortcuts")
        print("Stopping Steam for a moment ...")
        if not stop_steam():
            raise SystemExit("Steam did not stop")
    try:
        for cfg in user_files():
            path = os.path.join(cfg, "shortcuts.vdf")
            items = load_shortcuts(path)
            shortcuts = entries(items)
            if cmd == "add":
                exe, start_dir = argv[3], argv[4]
                quoted = '"%s"' % exe
                appid = shortcut_appid(quoted, name)
                def ours(e):
                    devkit = (field(e, "Devkit") or ("int", 0))[1]
                    return ((field(e, "AppName") or "") == name and not devkit) or \
                        (replace is not None and devkit and (field(e, "DevkitGameID") or "") == replace)
                for _, e in shortcuts:
                    if ours(e) and field(e, "appid")[1] != appid:
                        remove_compat(field(e, "appid")[1])
                        for f in glob.glob(os.path.join(cfg, "grid", "%d*" % field(e, "appid")[1])):
                            os.remove(f)
                keep_entries = [(k, e) for k, e in shortcuts if not ours(e)]
                entry = [("appid", ("int", appid)), ("appname", name), ("Exe", quoted), ("StartDir", '"%s"' % start_dir),
                         ("icon", icon), ("ShortcutPath", ""), ("LaunchOptions", ""), ("IsHidden", ("int", 0)),
                         ("AllowDesktopConfig", ("int", 1)), ("AllowOverlay", ("int", 1)), ("OpenVR", ("int", 1 if vr else 0)),
                         ("Devkit", ("int", 0)), ("DevkitGameID", ""), ("DevkitOverrideAppID", ("int", 0)),
                         ("LastPlayTime", ("int", 0)), ("FlatpakAppID", ""), ("tags", [])]
                keep_entries.append(("", entry))
                renumbered = [(str(i), e) for i, (_, e) in enumerate(keep_entries)]
                items = [(k, renumbered if k.lower() == "shortcuts" else v) for k, v in items]
                save_shortcuts(path, items)
                if compat:
                    set_compat(appid, compat)
                if art:
                    copy_art(cfg, art, appid)
                print("%s: %s added (app id %d)" % (cfg.split("/")[-2], name, appid))
            else:
                gone = []
                kept = []
                for k, e in shortcuts:
                    devkit = (field(e, "Devkit") or ("int", 0))[1]
                    match = ((field(e, "DevkitGameID") or "") == name and devkit) if cmd == "remove-devkit" \
                        else ((field(e, "AppName") or "") == name and not devkit)
                    (gone if match else kept).append(e)
                if gone:
                    renumbered = [(str(i), e) for i, e in enumerate(kept)]
                    items = [(k, renumbered if k.lower() == "shortcuts" else v) for k, v in items]
                    save_shortcuts(path, items)
                    for e in gone:
                        old = field(e, "appid")[1]
                        remove_compat(old)
                        for f in glob.glob(os.path.join(cfg, "grid", "%d*" % old)):
                            os.remove(f)
                    print("%s: %s removed" % (cfg.split("/")[-2], name))
    finally:
        if not keep:
            start_steam(was_service)
    if cmd == "add" and (refresh is not None or eye is not None):
        set_steamvr(shortcut_appid('"%s"' % argv[3], name), refresh, eye)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
