#!/bin/sh
# Builds backend/airsvc for the monitor in a Debian 13 container (needs Docker).
set -e
cd "$(dirname "$0")"
docker build -q -t qpam-airsvc-build . >/dev/null
docker run --rm -u "$(id -u):$(id -g)" -v "$PWD":/src qpam-airsvc-build make
file airsvc 2>/dev/null || ls -l airsvc
