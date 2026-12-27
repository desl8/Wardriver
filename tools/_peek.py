import sys, time, serial
port = sys.argv[1]; baud = int(sys.argv[2]); secs = float(sys.argv[3])
try:
    s = serial.Serial(port, baud, timeout=0.2)
except Exception as e:
    print("ERR", e); sys.exit(1)
end = time.time() + secs
buf = b""
while time.time() < end:
    d = s.read(4096)
    if d:
        buf += d
s.close()
sys.stdout.write(buf.decode("utf-8", "replace"))
