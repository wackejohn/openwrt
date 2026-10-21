#!/usr/bin/env bash
dirname=$(sh scripts/getver.sh)
mkdir -p ../../Openwrt_Img/$(basename `pwd`)/$dirname/
cp -r bin/ ../../Openwrt_Img/$(basename `pwd`)/$dirname/
