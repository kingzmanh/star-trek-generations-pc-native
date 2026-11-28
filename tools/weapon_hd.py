"""Weapon HD pack: AI-upscaled versions of the game's weapon frames.

1. Dump the frames: run the game with STG_WPNDUMP=<folder> in the compact HUD
   (Video > Panels > Compact HUD); every new weapon frame is saved as
   <hash>.tga (the hash is how the game finds it again).
2. python tools/weapon_hd.py <dump folder> [model]
   upscales them 4x with Real-ESRGAN (Waifu2x-Extension-GUI's engine,
   default model Anime-HQ-W4xEX) and writes hd/weapon_hd.pack, which the
   game loads at start (present.c hd_load): "WHD1", count, then per frame
   hash (u64), w, h (u32), w*h premultiplied ARGB (little endian).
Frames already in the pack are kept; new ones are added.
"""
import os
import struct
import subprocess
import sys
import tempfile

from PIL import Image

ESRGAN = r"C:\Users\Msi\Downloads\Waifu2x-Extension-GUI-v3.143.01-Premium-Win64\waifu2x-extension-gui\realesrgan-ncnn-vulkan"
HERE = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PACK = os.path.join(HERE, "hd", "weapon_hd.pack")


def read_pack(path):
    frames = {}
    if not os.path.exists(path):
        return frames
    with open(path, "rb") as f:
        if f.read(4) != b"WHD1":
            return frames
        (n,) = struct.unpack("<I", f.read(4))
        for _ in range(n):
            h, w, ht = struct.unpack("<QII", f.read(16))
            frames[h] = (w, ht, f.read(w * ht * 4))
    return frames


def premultiplied_argb(img):
    img = img.convert("RGBA")
    out = bytearray()
    for r, g, b, a in img.getdata():
        out += bytes((b * a // 255, g * a // 255, r * a // 255, a))
    return bytes(out)


def main():
    if len(sys.argv) < 2:
        print(__doc__)
        return
    src = sys.argv[1]
    model = sys.argv[2] if len(sys.argv) > 2 else "Anime-HQ-W4xEX"
    frames = read_pack(PACK)
    todo = [f for f in os.listdir(src) if f.lower().endswith(".tga") and int(f[:16], 16) not in frames]
    print("%d frames in the pack, %d new" % (len(frames), len(todo)))
    if todo:
        with tempfile.TemporaryDirectory() as tin, tempfile.TemporaryDirectory() as tout:
            for f in todo:
                Image.open(os.path.join(src, f)).convert("RGBA").save(os.path.join(tin, f[:-4] + ".png"))
            exe = os.path.join(ESRGAN, "realesrgan-ncnn-vulkan_waifu2xEX.exe")
            subprocess.run([exe, "-i", tin, "-o", tout, "-n", model, "-s", "4", "-m", "models"],
                           cwd=ESRGAN, check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
            for f in todo:
                img = Image.open(os.path.join(tout, f[:-4] + ".png"))
                frames[int(f[:16], 16)] = (img.width, img.height, premultiplied_argb(img))
    os.makedirs(os.path.dirname(PACK), exist_ok=True)
    with open(PACK, "wb") as f:
        f.write(b"WHD1" + struct.pack("<I", len(frames)))
        for h, (w, ht, px) in sorted(frames.items()):
            f.write(struct.pack("<QII", h, w, ht) + px)
    print("wrote %s: %d frames, %.1f MB" % (PACK, len(frames), os.path.getsize(PACK) / 1e6))


if __name__ == "__main__":
    main()
