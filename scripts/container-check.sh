#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 nxtlvltech
#
# container-check.sh - source it, do not run it:   source scripts/container-check.sh
# xen_gpu_containers prints the names of the running docker / podman containers that can reach the cards, one line,
# space separated (nothing = none). A container counts when it is privileged, has a /dev/dri device (--device) or a
# device cgroup rule for the DRM major (226), or bind-mounts /dev or /dev/dri. Containers that map no card (a web
# server, a database) are not counted, nor this project's own (label org.xenithium=1: their servers are seen as
# processes). A container that cannot be inspected is counted (we cannot tell).
# XEN_OTHER_CONTAINERS_OK=1 skips the check (xen_gpu_containers prints nothing).
xen_gpu_containers() {
  [[ "${XEN_OTHER_CONTAINERS_OK:-0}" == 1 ]] && return 0
  local tool id line name label priv devs rules mounts hit out=()
  for tool in docker podman; do
    command -v "$tool" >/dev/null 2>&1 || continue
    for id in $("$tool" ps -q --no-trunc 2>/dev/null || true); do
      line=$("$tool" inspect --format '{{.Name}}|{{index .Config.Labels "org.xenithium"}}|{{.HostConfig.Privileged}}|{{range .HostConfig.Devices}}{{.PathOnHost}} {{end}}|{{range .HostConfig.DeviceCgroupRules}}{{.}};{{end}}|{{range .Mounts}}{{.Source}} {{end}}' "$id" 2>/dev/null) || line="$id|||||"
      IFS='|' read -r name label priv devs rules mounts <<<"$line"
      name=${name#/}
      [[ "$label" == 1 ]] && continue
      hit=0
      [[ "$priv" == true || "$line" == "$id|||||" ]] && hit=1
      [[ " $devs" == *" /dev/dri"* ]] && hit=1
      [[ "$rules" == *"226:"* ]] && hit=1
      local m
      for m in $mounts; do [[ "$m" == /dev || "$m" == /dev/ || "$m" == /dev/dri || "$m" == /dev/dri/* ]] && hit=1; done
      [[ $hit == 1 ]] && out+=("$name")
    done
  done
  printf '%s' "${out[*]:-}"
}
