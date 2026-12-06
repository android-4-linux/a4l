// SPDX-License-Identifier: Apache-2.0
// Provenance: original a4l test fixture. No GPL-3.0 sources.
//
// For `acl-ndk-probe --glhost`. A library that links a4l's libGLESv1_CM.so, as
// SDL2 does for its OpenGL ES 1 renderer, and calls an ES 1 entry point
// through it. Its loader refuses it unless libGLESv1_CM.so defines the
// function, and the call has to reach the host's GL and come back.
extern void glMatrixMode(unsigned int mode);
// Calls another SDL2 build links (the SDL sample in the test corpus), which
// SuperTuxKart's does not: each one must resolve for the library to load.
extern void glPushMatrix(void);
extern void glTranslatef(float x, float y, float z);
extern void glRotatef(float angle, float x, float y, float z);
extern void glPopMatrix(void);

// No context is current, so the call does nothing: that it reaches Mesa and
// returns is the test. 42 is the probe's pass.
__attribute__((visibility("default"))) int acl_gl_host_call(void) {
  glMatrixMode(0x1700 /* GL_MODELVIEW */);
  glPushMatrix();
  glTranslatef(1.0f, 2.0f, 3.0f);
  glRotatef(90.0f, 0.0f, 0.0f, 1.0f);
  glPopMatrix();
  return 42;
}
