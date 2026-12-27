// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#version 460

layout(location = 0) flat out uint instance_index;
layout(location = 1) flat out uint base_instance;

void main() {
    gl_Position = vec4(0.0, 0.0, 0.0, 1.0);
    gl_PointSize = 1.0;
    instance_index = uint(gl_InstanceIndex);
    base_instance = uint(gl_BaseInstance);
}
