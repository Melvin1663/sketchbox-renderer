// Sketchbox drawing engine: owns the GL renderer, images, fonts and the SbApi table sketches call.
#pragma once
#define SB_HOST
#include "../include/sketchbox.h"
#include "gl.h"
#include <string>

namespace engine {

bool init();                                  // GL context must be current
SbApi* api();
void setSketchPath(const std::string& dir);   // with trailing slash
void resetForSketch();                        // forget images/fonts/state of the previous sketch
// Frame control (host side)
void beginFrame(int frameIndex);              // binds the canvas, resets per-frame style state
void endFrame();                              // flushes everything to the canvas
int canvasWidth();
int canvasHeight();
int length();
float frameRateValue();
GLuint canvasTexture();                       // RGBA8, row 0 = bottom (GL)
GLuint canvasFbo();
void log(const std::string& s);               // goes to the host console callback
void setLogCallback(void (*cb)(const char*));
std::string takeErrors();
// App (host) helpers
void markHostResources();                     // fonts/images loaded so far belong to the app and survive resetForSketch()
void saveStyle();                             // store the sketch's style and start from defaults (for drawing the UI)
void restoreStyle();
int uiCells(PFont mono, uint32_t cp);         // columns a character takes in the app's monospaced text: 2 for Chinese, Japanese, Korean, ...
void targetCanvas();                          // draw into the sketch canvas (default)
void targetWindow(int w, int h);              // draw into the window's back buffer
void drawCanvas(float x0, float y0, float x1, float y1);   // the canvas, scaled into this rectangle
void updateCanvasMips();                      // after a sketch frame, so the scaled preview stays smooth
void flushNow();
// Several built sketches can stay alive: each keeps its images, fonts, canvas and settings while another is shown.
struct SketchState;
SketchState* stashSketch();                   // moves the current sketch's resources out; the engine is left fresh
void restoreSketch(SketchState* s);           // drops the current sketch and brings a stashed one back (frees s)
void destroySketch(SketchState* s);

}  // namespace engine
