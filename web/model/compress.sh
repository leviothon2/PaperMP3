#!/usr/bin/env bash
# raw.glb -> papermp3.glb. Normals keep 14 bits: 8-bit normals show bands on the curvature-continuous edges.
set -euo pipefail
t=$(mktemp -d); trap 'rm -rf "$t"' EXIT
npx gltf-transform webp "$1" "$t/a.glb" --quality 88
npx gltf-transform weld "$t/a.glb" "$t/b.glb"
npx gltf-transform meshopt "$t/b.glb" "$2" --level medium --quantize-position 16 --quantize-normal 14 --quantize-texcoord 14
