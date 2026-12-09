// Simple Camera, VISE build: overlay frame boundaries (see overlay.cpp).
#pragma once

void overlayStart();      // once, at plugin init
void overlayBeginFrame(); // before the script runs this tick
void overlayToasts();     // after it: notifications on top
void overlayEndFrame();   // publish the frame's draw list
