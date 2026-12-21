#!/usr/bin/env python3
"""P2: drives a guest that src/p2-guests/run.sh runs, by steps that wait for what the screen shows (used by leopard.sh).

usage: steps.py <record> <steps.json> <list> <pictures folder>

<steps.json> holds named lists of steps; <list> is run, in order, in the guest of <record>, a run.sh record whose guest
runs without steps of its own. drive.py's waits are for a time or for a still screen; how long a screen takes here varies
too much with the load of the host for either, so:
  {"see": "label", "timeout": 1800}   waits until the screen shows the picture <list>-<label>+X+Y.png of the pictures folder
                                      at X,Y in two looks 2 s apart (at most 1 % of its pixels more than 64 of 255 off in a
                                      colour), and puts the screendump into screens/run_<label>.png
  {"click": [x, y], "count": 1}  {"key": "meta_l-q", "again": s}  {"type": "text"}  {"sleep": s}
                                      as in drive.py, whose functions send them; "type" sends five keys a second at most, as
                                      the emulated keyboard queues 16 events (hw/input/hid.h QUEUE_LENGTH) and loses the rest.
                                      A click or a key can be lost: while the picture seen before it still shows and the one
                                      waited for does not, a click is sent again every minute, a key with "again" every s
                                      seconds
  {"link": false}                     unplugs the guest's network card, true plugs it in (QEMU's set_link)
Each step is written to <record>/steps.txt. Needs ImageMagick (magick) to read the pictures.
Exits 0 when all steps are done; 1 when a picture does not show in time, whose name and last screendump
(screens/run_missed-<label>.png) it tells, or the guest is gone.
"""
import glob, json, os, re, subprocess, sys, time

sys.dont_write_bytecode = True
sys.path.insert(0, "/Volumes/osport/common/tools/qemu")
import drive


def picture(folder, name):
    files = glob.glob(os.path.join(glob.escape(folder), name + "+*+*.png"))
    if len(files) != 1:
        raise SystemExit("steps: %d pictures %s in %s" % (len(files), name, folder))
    x, y = map(int, re.search(r"\+(\d+)\+(\d+)\.png$", files[0]).groups())
    w, h = map(int, subprocess.check_output(["magick", "identify", "-format", "%w %h", files[0]]).split())
    rgb = subprocess.check_output(["magick", files[0], "-depth", "8", "rgb:-"])
    assert len(rgb) == 3 * w * h, files[0]
    return x, y, w, h, rgb


def shows(scr, pic):
    sw, sh, data = scr
    x, y, w, h, rgb = pic
    if x + w > sw or y + h > sh:
        return False
    off, limit = 0, w * h // 100
    for row in range(h):
        at = 3 * ((y + row) * sw + x)
        a, b = data[at:at + 3 * w], rgb[3 * w * row:3 * w * (row + 1)]
        if a != b:
            off += sum(max(abs(a[i] - b[i]), abs(a[i + 1] - b[i + 1]), abs(a[i + 2] - b[i + 2])) > 64
                       for i in range(0, 3 * w, 3))
            if off > limit:
                return False
    return True


def main():
    record, steps_file, name, folder = sys.argv[1:]
    steps = json.load(open(steps_file))[name]
    pics = {s["see"]: picture(folder, name + "-" + s["see"]) for s in steps if "see" in s}
    line = open(os.path.join(record, "logs", "run.cmdline")).read()
    sock = re.search(r"unix:(\S+?),server,nowait", line).group(1)
    qsock = re.search(r"unix:(\S+?),server=on,wait=off", line).group(1)
    log = open(os.path.join(record, "steps.txt"), "a")
    t0 = time.time()

    def shot(label):
        drive.mon(sock, ["screendump %s -f png" % os.path.join(record, "screens", "run_%s.png" % label)])

    def send(step):
        if "click" in step:
            drive.click(qsock, *step["click"], count=step.get("count", 1))
        else:
            drive.mon(sock, ["sendkey " + step["key"]])

    seen = last = None  # the picture seen last, and the click or key after it that may be sent again
    for step in steps:
        log.write("[%7.1f] %s\n" % (time.time() - t0, json.dumps(step)))
        log.flush()
        if "see" in step:
            label, looks, end = step["see"], 0, time.time() + step.get("timeout", 1800)
            every = last.get("again", 60) if last else 60
            again = time.time() + every
            while looks < 2:
                scr = drive.screen(qsock)
                looks = looks + 1 if shows(scr, pics[label]) else 0
                if not looks and last and time.time() > again:
                    if shows(scr, pics[seen]):
                        log.write("[%7.1f] again %s\n" % (time.time() - t0, json.dumps(last)))
                        log.flush()
                        send(last)
                    again = time.time() + every
                if looks < 2 and time.time() > end:
                    shot("missed-" + label)
                    log.write("[%7.1f] %s did not show\n" % (time.time() - t0, label))
                    raise SystemExit("steps: %s did not show, see %s/screens/run_missed-%s.png" % (label, record, label))
                time.sleep(2)
            shot(label)
            seen, last = label, None
        elif "click" in step:
            send(step)
            last = step if seen else None
        elif "key" in step:
            send(step)
            last = step if seen and "again" in step else None
        elif "type" in step:
            last = None
            for c in step["type"]:
                drive.mon(sock, [drive.sendkey_cmd(c)])
                time.sleep(0.2)
        elif "link" in step:
            card = re.search(r"([\w.]+): index=\d+,type=nic", drive.mon(sock, ["info network"])).group(1)
            drive.mon(sock, ["set_link %s %s" % (card, "on" if step["link"] else "off")])
        elif "sleep" in step:
            time.sleep(step["sleep"])
        else:
            raise SystemExit("steps: unknown step %r" % step)
    log.write("[%7.1f] done\n" % (time.time() - t0))


if __name__ == "__main__":
    try:
        main()
    except OSError as e:
        raise SystemExit("steps: the guest is gone: %s" % e)
