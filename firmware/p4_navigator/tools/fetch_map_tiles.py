#!/usr/bin/env python3
"""
Download offline map tiles for the cyberdeck's GPS map and lay them out for the SD card:

    <out>/maps/<z>/<x>/<y>.jpg   (copy the "maps" folder to the root of the microSD)

Default source: USGS The National Map imagery (US public domain, satellite look).
Other source: USGS Topo (US public domain, topographic street-style map).

Examples:
    python fetch_map_tiles.py --lat 40.7128 --lon -74.0060 --radius-km 15
    python fetch_map_tiles.py --lat 40.7128 --lon -74.0060 --radius-km 50 --zmin 8 --zmax 14
    python fetch_map_tiles.py --lat 40.7 --lon -74.0 --radius-km 5 --source topo --out E:\\
    python fetch_map_tiles.py --bbox 24.5 -125 49.5 -66.9 --zmin 3 --zmax 9   (whole lower-48 overview)

The deck also fills missing tiles by itself whenever it is on WiFi, so this script is
only needed to prepare an area for offline use.
"""
import argparse
import math
import os
import sys
import time
import urllib.request

SOURCES = {
    "imagery": "https://basemap.nationalmap.gov/arcgis/rest/services/USGSImageryOnly/MapServer/tile/{z}/{y}/{x}",
    "topo": "https://basemap.nationalmap.gov/arcgis/rest/services/USGSTopo/MapServer/tile/{z}/{y}/{x}",
}
UA = "cyberdeck-map-prep/1.0"


def tile_xy(lat, lon, z):
    n = 2 ** z
    x = int((lon + 180.0) / 360.0 * n)
    s = math.sin(math.radians(lat))
    y = int((0.5 - math.log((1 + s) / (1 - s)) / (4 * math.pi)) * n)
    return max(0, min(n - 1, x)), max(0, min(n - 1, y))


def bbox(lat, lon, radius_km):
    dlat = radius_km / 110.574
    dlon = radius_km / (111.320 * math.cos(math.radians(lat)))
    return lat - dlat, lon - dlon, lat + dlat, lon + dlon


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--lat", type=float)
    ap.add_argument("--lon", type=float)
    ap.add_argument("--bbox", type=float, nargs=4, metavar=("S", "W", "N", "E"),
                    help="area by bounding box instead of --lat/--lon/--radius-km")
    ap.add_argument("--radius-km", type=float, default=10)
    ap.add_argument("--zmin", type=int, default=6)
    ap.add_argument("--zmax", type=int, default=16, help="16 is street level (~2.4 m/pixel)")
    ap.add_argument("--source", choices=SOURCES, default="imagery")
    ap.add_argument("--out", default=".", help="folder that receives maps/ (e.g. the SD card drive)")
    ap.add_argument("--delay", type=float, default=0.15, help="seconds between requests (be polite)")
    ap.add_argument("--dry-run", action="store_true", help="only count tiles")
    ap.add_argument("--name", default="area", help="label written to maps/areas.txt (the deck limits pan/zoom to these areas)")
    a = ap.parse_args()

    if a.bbox:
        s_lat, w_lon, n_lat, e_lon = a.bbox
    elif a.lat is not None and a.lon is not None:
        s_lat, w_lon, n_lat, e_lon = bbox(a.lat, a.lon, a.radius_km)
    else:
        ap.error("give --lat/--lon or --bbox")
    jobs = []
    for z in range(a.zmin, a.zmax + 1):
        x0, y1 = tile_xy(s_lat, w_lon, z)
        x1, y0 = tile_xy(n_lat, e_lon, z)
        for x in range(x0, x1 + 1):
            for y in range(y0, y1 + 1):
                jobs.append((z, x, y))
    print(f"{len(jobs)} tiles, zoom {a.zmin}-{a.zmax}, ~{len(jobs) * 18 / 1024:.0f} MB estimated")
    if a.dry_run:
        return

    # record the covered area so the deck can keep the view inside it
    os.makedirs(os.path.join(a.out, "maps"), exist_ok=True)
    meta = os.path.join(a.out, "maps", "areas.txt")
    lines = []
    if os.path.exists(meta):
        lines = [l for l in open(meta).read().splitlines() if l.strip() and not l.startswith(a.name + " ")]
    lines.append(f"{a.name} {s_lat:.5f} {w_lon:.5f} {n_lat:.5f} {e_lon:.5f} {a.zmin} {a.zmax}")
    open(meta, "w").write("\n".join(lines) + "\n")

    url_t = SOURCES[a.source]
    done = skipped = failed = 0
    t0 = time.time()
    for i, (z, x, y) in enumerate(jobs):
        base = os.path.join(a.out, "maps", str(z), str(x))
        if any(os.path.exists(os.path.join(base, f"{y}.{e}")) for e in ("jpg", "png")):
            skipped += 1
            continue
        try:
            req = urllib.request.Request(url_t.format(z=z, x=x, y=y), headers={"User-Agent": UA})
            with urllib.request.urlopen(req, timeout=20) as r:
                data = r.read()
            ext = "png" if data[:4] == b"\x89PNG" else "jpg" if data[:2] == b"\xff\xd8" else None
            if ext and len(data) > 800:
                os.makedirs(base, exist_ok=True)
                with open(os.path.join(base, f"{y}.{ext}"), "wb") as f:
                    f.write(data)
                done += 1
            else:
                failed += 1
        except Exception as e:  # network hiccup: keep going, rerun later to fill gaps
            failed += 1
            if failed < 5:
                print(f"  z{z} {x}/{y}: {e}")
        if i % 50 == 0:
            el = time.time() - t0
            print(f"\r{i + 1}/{len(jobs)}  new {done}  skipped {skipped}  failed {failed}  {el:.0f}s", end="")
        time.sleep(a.delay)
    print(f"\nDone: {done} downloaded, {skipped} already there, {failed} failed.")
    print(f"Copy '{os.path.join(a.out, 'maps')}' to the root of the deck's microSD card.")


if __name__ == "__main__":
    sys.exit(main())
