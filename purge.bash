#!/usr/bin/env bash

rm -rf ./.cache ./saved_game ./logs
find ./build -mindepth 1 -maxdepth 1 ! -name '_deps' -exec rm -rf -- {} +