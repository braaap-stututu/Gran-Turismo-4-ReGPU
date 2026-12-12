// hud_art.h: the race HUD's pictures, drawn as shapes. All measures are in the originals' texels; each shape was
// fitted so that, averaged back down to those texels, it gives the original picture.
#include "hal/hud_art.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <list>
#include <new>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#include "host/log.h"

namespace
{
using hal::GsTexture;
constexpr int N = int(hal::kHudArtScale);

// A stroke: a line through points, each corner rounded by its radius, cut square at its ends and to a box.
// The horizontal parts of the numerals are kPen wide, the upright ones a little more (Glyph::pen)
struct Point { float x, y, r = 0; };
struct Box { float x0, y0, x1, y1; };
struct Stroke { std::vector<Point> p; Box clip{ 0, 0.94f, 82, 17.06f }; };
struct Glyph { char c; int x, y; float pen; std::vector<Stroke> strokes; }; // x, y: its cell in the font's picture
constexpr float kPen = 2.34f;
constexpr int kCellW = 14, kCellH = 18;

// The race numerals' font (one picture, two rows of 14 x 18 cells), in each cell's texels
const Glyph kNumeralGlyphs[] = {
    { 'R', 1, 1, 2.34f, { { { { 2.51f, 0.94f }, { 2.51f, 17.06f } } },
                           { { { 2.51f, 2.11f }, { 11.5f, 2.11f, 2.2f }, { 11.5f, 9.07f, 2.2f }, { 2.51f, 9.07f } } },
                           { { { 4.67f, 9.27f }, { 12.16f, 18.2f } }, { 0, 9.07f, 14, 17.06f } } } },
    { 'N', 16, 1, 2.33f, { { { { 2.92f, 0.94f }, { 2.92f, 17.06f } } },
                           { { { 11.09f, 0.94f }, { 11.09f, 17.06f } } },
                           { { { 3.43f, -0.5f }, { 10.62f, 18.5f } }, { 1.75f, 0.94f, 12.26f, 17.06f } } } },
    { 'D', 31, 1, 2.33f, { { { { 2.51f, 0.94f }, { 2.51f, 17.06f } } },
                           { { { 2.51f, 2.11f }, { 11.11f, 2.11f, 2.52f }, { 11.11f, 15.89f, 2.52f }, { 2.51f, 15.89f } } } } },
    { '9', 46, 1, 2.45f, { { { { 11.44f, 7 }, { 11.44f, 2.11f, 2.52f }, { 2.5f, 2.11f, 2.52f }, { 2.5f, 10.09f, 2.52f }, { 11.44f, 10.09f } } },
                           { { { 11.44f, 6 }, { 11.44f, 15.89f, 2.52f }, { 2.42f, 15.89f } } } } },
    { '8', 61, 1, 2.55f, { { { { 7, 8.78f }, { 2.31f, 8.78f, 2.65f }, { 2.31f, 2.11f, 2.65f }, { 11.29f, 2.11f, 2.65f }, { 11.29f, 8.78f, 2.65f }, { 7, 8.78f } } },
                           { { { 7, 8.78f }, { 2.32f, 8.78f, 2.65f }, { 2.32f, 15.89f, 2.65f }, { 11.31f, 15.89f, 2.65f }, { 11.31f, 8.78f, 2.65f }, { 7, 8.78f } } } } },
    { '7', 76, 1, 2.49f, { { { { 1.01f, 2.11f }, { 11.19f, 2.11f, 0.59f }, { 11.19f, 3.01f, 0.59f }, { 4.76f, 17.6f }, { 4.33f, 18.6f } } } } },
    { '6', 91, 1, 2.65f, { { { { 2.34f, 11 }, { 2.34f, 15.89f, 2.48f }, { 11.33f, 15.89f, 2.48f }, { 11.33f, 7.88f, 2.48f }, { 2.34f, 7.88f } } },
                           { { { 2.34f, 12 }, { 2.34f, 2.11f, 2.48f }, { 11.59f, 2.11f } } } } },
    { '5', 106, 1, 2.62f, { { { { 11.47f, 2.11f }, { 2.33f, 2.11f } } },
                           { { { 2.33f, 0.94f }, { 2.33f, 9.05f } } },
                           { { { 2.33f, 7.88f }, { 11.3f, 7.88f, 2.44f }, { 11.3f, 15.89f, 2.44f }, { 1.05f, 15.89f } } } } },
    { '4', 1, 20, 2.39f, { { { { 6.8f, -0.5f }, { 1.77f, 12.02f } }, { 1, 0.94f, 14, 12.29f } },
                           { { { 1, 11.12f }, { 12.59f, 11.12f } } },
                           { { { 10.11f, 0.94f }, { 10.11f, 17.06f } } } } },
    { '3', 16, 20, 2.56f, { { { { 1.75f, 2.11f }, { 11.3f, 2.11f, 2.43f }, { 11.3f, 8.85f, 2.43f }, { 2.35f, 8.85f } } },
                           { { { 2.35f, 8.85f }, { 11.3f, 8.85f, 2.43f }, { 11.3f, 15.89f, 2.43f }, { 1.01f, 15.89f } } } } },
    { '2', 31, 20, 2.58f, { { { { 1.76f, 2.11f }, { 11.26f, 2.11f, 2.34f }, { 11.26f, 8.83f, 2.34f }, { 2.32f, 8.83f, 2.34f }, { 2.32f, 17.06f } } },
                           { { { 1.82f, 15.89f }, { 12.58f, 15.89f } } } } },
    { '0', 46, 20, 2.62f, { { { { 2.36f, 9 }, { 2.36f, 2.11f, 2.93f }, { 11.35f, 2.11f, 2.93f }, { 11.35f, 15.89f, 2.93f }, { 2.36f, 15.89f, 2.93f }, { 2.36f, 9 } } } } },
    { '1', 61, 20, 2.33f, { { { { 5.1f, 0.94f }, { 5.1f, 17.06f } } },
                           { { { 1.41f, 2.11f }, { 5.1f, 2.11f } } } } },
};
// the speed panel's unit, in the panel's texels
const std::vector<Stroke> kMph{
    { { { 54.76f, 6.59f }, { 54.76f, 10.75f } } },
    { { { 54.76f, 7.09f }, { 58.25f, 7.09f, 1.04f }, { 58.25f, 10.75f } } },
    { { { 58.25f, 8.69f }, { 58.25f, 7.09f, 1.04f }, { 61.62f, 7.09f, 1.04f }, { 61.62f, 10.75f } } },
    { { { 64.77f, 6.59f }, { 64.77f, 12 } } },
    { { { 64.77f, 7.09f }, { 68.62f, 7.09f, 1.04f }, { 68.62f, 10.25f, 1.04f }, { 64.77f, 10.25f } } },
    { { { 71.51f, 5 }, { 71.51f, 10.75f } } },
    { { { 71.51f, 7.09f }, { 75.37f, 7.09f, 1.04f }, { 75.37f, 10.75f } } },
};
const std::vector<Stroke> kKmh{
    { { { 53.76f, 5 }, { 53.76f, 10.75f } } },
    { { { 54.06f, 8.9f }, { 58.31f, 5.78f } }, { 0, 6.54f, 82, 10.75f } },
    { { { 54.66f, 8.4f }, { 58.47f, 11.46f } }, { 0, 6.54f, 82, 10.75f } },
    { { { 59.86f, 6.58f }, { 59.86f, 10.75f } } },
    { { { 59.86f, 7.08f }, { 63.27f, 7.08f, 1.07f }, { 63.27f, 10.75f } } },
    { { { 63.27f, 8.68f }, { 63.27f, 7.08f, 1.07f }, { 66.76f, 7.08f, 1.07f }, { 66.76f, 10.75f } } },
    { { { 72.03f, 4.25f }, { 68.18f, 12.1f } }, { 0, 5, 82, 11.35f } },
    { { { 73.76f, 5 }, { 73.76f, 10.75f } } },
    { { { 73.76f, 7.08f }, { 77.51f, 7.08f, 1.07f }, { 77.51f, 10.75f } } },
};

// A filled shape's edge, as TrueType has it: straight lines between its points, and quadratic curves towards those
// marked as controls (between two controls, through their middle). Holes run the other way round
struct Node { float x, y; bool control = false; };
using Contour = std::vector<Node>;

// The race's italic numerals and signs (one picture), in its texels
const std::vector<Contour> kItalics{
    // C
    { { 21.42f, 3.44f }, { 20, 7.96f }, { 15.72f, 6.99f, true }, { 9.47f, 12.56f, true }, { 8.06f, 20.67f, true }, { 11.29f, 24.7f, true }, { 15.11f, 23.88f }, { 13.69f, 28.79f }, { 10.34f, 29.88f, true }, { 3.86f, 27.39f, true }, { 1.56f, 20.38f, true }, { 3.94f, 11.69f, true }, { 11.63f, 3.59f, true }, { 20.46f, 1.83f, true } },
    // r
    { { 21.76f, 11.38f }, { 26.81f, 11.38f }, { 27.39f, 12.78f }, { 28.77f, 10.86f, true }, { 31.3f, 10.96f }, { 29.88f, 15.91f }, { 26.06f, 15.52f, true }, { 23.78f, 22.38f, true }, { 21.68f, 29.23f }, { 16.3f, 29.23f } },
    // 7
    { { 39.56f, 2 }, { 56.8f, 2 }, { 57, 2.74f }, { 40.16f, 27.97f }, { 34.91f, 27.97f }, { 49.49f, 6.03f }, { 38.37f, 6.03f } },
    // 5
    { { 72.35f, 2.03f }, { 83.13f, 2.03f }, { 82, 6 }, { 74.81f, 6 }, { 72.37f, 10.26f }, { 77.87f, 10.55f, true }, { 79.99f, 16.81f, true }, { 77.15f, 24.07f, true }, { 70.5f, 28.22f, true }, { 62.96f, 28.01f, true }, { 60, 23.98f, true }, { 63.71f, 20.89f }, { 65.07f, 23.61f, true }, { 69.86f, 24.34f, true }, { 75.34f, 18.57f, true }, { 71.85f, 12.36f, true }, { 65.1f, 16.22f } },
    // 4
    { { 103.9f, 1.98f }, { 108.78f, 1.98f }, { 103.41f, 19.75f }, { 105.44f, 19.75f }, { 104.3f, 23.79f }, { 102.2f, 23.79f }, { 100.75f, 28.03f }, { 96.16f, 28.03f }, { 97.43f, 23.79f }, { 86.94f, 23.79f }, { 87.34f, 21.36f } },
    { { 101.88f, 9.23f }, { 93.59f, 19.75f }, { 98.7f, 19.75f } },
    // !
    { { 116.02f, 2 }, { 120.54f, 2 }, { 116.42f, 13.59f }, { 113.28f, 13.59f } },
    { { 119.72f, 22.88f, true }, { 117.28f, 24.77f, true }, { 114.59f, 24.77f, true }, { 113.23f, 22.88f, true }, { 114, 20.2f, true }, { 116.43f, 18.31f, true }, { 119.12f, 18.31f, true }, { 120.48f, 20.2f, true } },
    // 8
    { { 11.35f, 34, true }, { 20.5f, 33.9f, true }, { 22.54f, 39.88f, true }, { 18.7f, 45.64f, true }, { 16.45f, 46.51f }, { 19.43f, 47.81f, true }, { 18.48f, 54.26f, true }, { 15.32f, 57.55f, true }, { 11.49f, 60.15f, true }, { 3.63f, 59.92f, true }, { 1.22f, 54.29f, true }, { 5.11f, 47.48f, true }, { 8.11f, 46.57f }, { 7.49f, 46.35f, true }, { 5.73f, 41.56f, true } },
    { { 17.42f, 39.54f, true }, { 16.39f, 37.54f, true }, { 14.03f, 37.54f, true }, { 11.73f, 39.54f, true }, { 10.83f, 42.36f, true }, { 11.87f, 44.35f, true }, { 14.23f, 44.35f, true }, { 16.53f, 42.36f, true } },
    { { 14.2f, 50.77f, true }, { 13.12f, 48.56f, true }, { 10.56f, 48.56f, true }, { 8.02f, 50.77f, true }, { 7, 53.9f, true }, { 8.09f, 56.11f, true }, { 10.65f, 56.11f, true }, { 13.18f, 53.9f, true } },
    // 
    { { 45.71f, 40.2f }, { 46.11f, 37.62f, true }, { 50.56f, 35.46f, true }, { 52.87f, 39.27f, true }, { 47.55f, 46.43f, true }, { 40.48f, 52.29f, true }, { 34.79f, 58.03f }, { 51.4f, 58.03f }, { 52.64f, 54.01f }, { 44.33f, 54.01f }, { 52.44f, 46.05f, true }, { 56.73f, 41.57f, true }, { 57.36f, 34.86f, true }, { 53.02f, 31.26f, true }, { 43.22f, 33.33f, true }, { 40.32f, 40.2f } },
    // 6
    { { 76.85f, 31.97f }, { 82.2f, 31.97f }, { 73.01f, 41.23f }, { 78.59f, 40.48f, true }, { 80.79f, 47.99f, true }, { 76.66f, 55.52f, true }, { 69.62f, 58.57f, true }, { 63.03f, 57.28f, true }, { 61.12f, 52.54f, true }, { 63.03f, 46.57f, true }, { 68.72f, 39.8f, true } },
    { { 75.22f, 47.63f, true }, { 73.85f, 44.95f, true }, { 70.61f, 44.95f, true }, { 67.49f, 47.63f, true }, { 66.33f, 51.42f, true }, { 67.79f, 54.09f, true }, { 71.03f, 54.09f, true }, { 74.15f, 51.42f, true } },
    // 9
    { { 104.47f, 32.53f, true }, { 106.69f, 37.69f, true }, { 104.09f, 45.35f, true }, { 90.6f, 58.02f }, { 85.8f, 58.02f }, { 94.87f, 48.73f }, { 89.12f, 49.63f, true }, { 87.04f, 42.05f, true }, { 90.77f, 34.89f, true }, { 97.9f, 31.48f, true } },
    { { 101.5f, 38.54f, true }, { 100.04f, 35.84f, true }, { 96.8f, 35.84f, true }, { 93.66f, 38.54f, true }, { 92.47f, 42.37f, true }, { 93.92f, 45.08f, true }, { 97.17f, 45.08f, true }, { 100.31f, 42.37f, true } },
    // 1
    { { 115.42f, 31.97f }, { 123.53f, 31.97f }, { 115.53f, 58.02f }, { 110.54f, 58.02f }, { 117.37f, 35.99f }, { 113.93f, 35.99f } },
    // "
    { { 4.63f, 64.01f }, { 9.18f, 64.01f }, { 5.12f, 75.63f }, { 1.97f, 75.63f } },
    { { 11.21f, 64.03f }, { 15.71f, 64.03f }, { 11.72f, 75.64f }, { 8.64f, 75.64f } },
    // ,
    { { 9.13f, 80.26f }, { 13.72f, 80.99f }, { 5.62f, 91.65f }, { 2.19f, 90.96f } },
    // 3
    { { 30.63f, 68.96f }, { 33.89f, 62.74f, true }, { 43.28f, 61.4f, true }, { 46.76f, 65.53f, true }, { 44.1f, 73.27f, true }, { 41.49f, 74.15f }, { 43.42f, 74.58f, true }, { 43.18f, 81.43f, true }, { 38.15f, 87.41f, true }, { 30.48f, 88.35f, true }, { 27.69f, 86.67f, true }, { 25.62f, 83.57f, true }, { 26.27f, 80.16f }, { 30.86f, 80.16f }, { 31, 84.34f, true }, { 36.6f, 83.4f, true }, { 38.88f, 78.51f, true }, { 37.2f, 75.76f, true }, { 34.77f, 75.86f }, { 36.62f, 71.96f }, { 38.08f, 73.15f, true }, { 41.75f, 68.43f, true }, { 39.55f, 65.28f, true }, { 35.61f, 67.65f, true }, { 35.64f, 68.96f } },
    // 0
    { { 57.77f, 62.3f, true }, { 67.72f, 61.54f, true }, { 70.17f, 68.64f, true }, { 68.79f, 75.2f, true }, { 66.24f, 81.06f, true }, { 62.24f, 85.73f, true }, { 57.29f, 88.68f, true }, { 50.02f, 86.86f, true }, { 49.82f, 74.82f, true } },
    { { 62.08f, 65.5f, true }, { 57.65f, 69.47f, true }, { 54.9f, 76.98f, true }, { 54.67f, 82.87f, true }, { 57.04f, 84.12f, true }, { 60.49f, 82.32f, true }, { 63.92f, 75.69f, true }, { 65.09f, 68.66f, true }, { 63.75f, 66.7f, true } },
    // +
    { { 84.39f, 62.2f }, { 88.62f, 62.2f }, { 86.78f, 68.9f }, { 93.31f, 68.9f }, { 92.48f, 73.29f }, { 85.45f, 73.29f }, { 83.67f, 80.04f }, { 79.18f, 80.04f }, { 81.19f, 73.25f }, { 74.34f, 73.25f }, { 75.54f, 68.99f }, { 82.35f, 68.99f } },
    // -
    { { 74.46f, 84.4f }, { 92.11f, 84.4f }, { 91.43f, 87.29f }, { 73.82f, 87.29f } },
    // /
    { { 109.08f, 62.18f }, { 112.22f, 62.18f }, { 100.82f, 80.82f }, { 97.76f, 80.82f } },
    // .
    { { 97.02f, 85 }, { 105.8f, 85 }, { 104.62f, 89.01f }, { 95.89f, 89.01f } },
};
// The labels over the position and the lap, each in its own picture's texels
const std::vector<Contour> kPosition{
    // P
    { { 4.75f, 5.22f }, { 10.83f, 5.22f }, { 14.11f, 5.22f, true }, { 14.11f, 11.56f, true }, { 10.83f, 11.56f }, { 7.27f, 11.56f }, { 7.27f, 15 }, { 4.75f, 15 } },
    { { 7.27f, 7.25f }, { 7.27f, 9.48f }, { 10.47f, 9.48f }, { 11.25f, 9.48f, true }, { 11.25f, 7.25f, true }, { 10.47f, 7.25f } },
    // o
    { { 24.53f, 13.19f, true }, { 22.15f, 15.23f, true }, { 17.66f, 15.23f, true }, { 15.27f, 13.19f, true }, { 15.27f, 9.36f, true }, { 17.66f, 7.32f, true }, { 22.15f, 7.32f, true }, { 24.53f, 9.36f, true } },
    { { 21.94f, 10.32f, true }, { 20.84f, 9.21f, true }, { 18.97f, 9.21f, true }, { 17.86f, 10.32f, true }, { 17.86f, 12.18f, true }, { 18.97f, 13.28f, true }, { 20.84f, 13.28f, true }, { 21.94f, 12.18f, true } },
    // o
    { { 59.23f, 13.19f, true }, { 56.85f, 15.23f, true }, { 52.36f, 15.23f, true }, { 49.97f, 13.19f, true }, { 49.97f, 9.36f, true }, { 52.36f, 7.32f, true }, { 56.85f, 7.32f, true }, { 59.23f, 9.36f, true } },
    { { 56.64f, 10.32f, true }, { 55.54f, 9.21f, true }, { 53.67f, 9.21f, true }, { 52.56f, 10.32f, true }, { 52.56f, 12.18f, true }, { 53.67f, 13.28f, true }, { 55.54f, 13.28f, true }, { 56.64f, 12.18f, true } },
    // s
    { { 30.99f, 9.96f }, { 30.86f, 8.98f, true }, { 29.62f, 8.98f }, { 29.03f, 8.98f, true }, { 28.66f, 9.36f, true }, { 28.66f, 9.98f }, { 28.7f, 10.09f, true }, { 32.35f, 10.57f, true }, { 34.04f, 11.37f, true }, { 34.04f, 12.61f }, { 34.04f, 13.89f, true }, { 31.97f, 15.23f, true }, { 30, 15.23f }, { 27.59f, 15.23f, true }, { 25.89f, 14.05f, true }, { 25.65f, 12.49f }, { 27.92f, 12.49f }, { 28.86f, 13.55f, true }, { 29.94f, 13.55f }, { 30.72f, 13.55f, true }, { 31.21f, 13.09f, true }, { 31.21f, 12.35f }, { 31.15f, 12.35f, true }, { 27.48f, 12.01f, true }, { 25.84f, 11.08f, true }, { 25.84f, 9.35f }, { 25.84f, 8.36f, true }, { 27.98f, 7.32f, true }, { 30.03f, 7.32f }, { 31.67f, 7.32f, true }, { 33.52f, 8.47f, true }, { 33.91f, 9.96f } },
    // i
    { { 35.49f, 5 }, { 38.01f, 5 }, { 38.01f, 7 }, { 35.49f, 7 } },
    { { 35.49f, 7.5f }, { 38.01f, 7.5f }, { 38.01f, 15 }, { 35.49f, 15 } },
    // i
    { { 45.99f, 5 }, { 48.51f, 5 }, { 48.51f, 7 }, { 45.99f, 7 } },
    { { 45.99f, 7.5f }, { 48.51f, 7.5f }, { 48.51f, 15 }, { 45.99f, 15 } },
    // t
    { { 40.48f, 5.5f }, { 43, 5.5f }, { 43, 7.5f }, { 44.73f, 7.5f }, { 44.73f, 9.5f }, { 43, 9.5f }, { 43, 13.28f }, { 43, 13.18f, true }, { 44.73f, 13.18f }, { 44.73f, 15 }, { 43, 15 }, { 40.48f, 15, true }, { 40.48f, 13.28f }, { 40.48f, 9.5f }, { 39.25f, 9.5f }, { 39.25f, 7.5f }, { 40.48f, 7.5f } },
    // n
    { { 60.76f, 7.5f }, { 63.2f, 7.5f }, { 63.2f, 8.44f }, { 63.88f, 7.82f, true }, { 65.39f, 7.32f, true }, { 65.73f, 7.32f }, { 67.01f, 7.32f, true }, { 68.76f, 8.81f, true }, { 68.76f, 9.89f }, { 68.76f, 15 }, { 66.25f, 15 }, { 66.25f, 10.5f }, { 66.25f, 9.91f, true }, { 65.65f, 9.52f, true }, { 64.76f, 9.52f }, { 63.87f, 9.52f, true }, { 63.28f, 9.91f, true }, { 63.28f, 10.5f }, { 63.28f, 15 }, { 60.76f, 15 } },
};
const std::vector<Contour> kLap{
    // L
    { { 7, 4.75f }, { 9.76f, 4.75f }, { 9.76f, 12.25f }, { 15.24f, 12.25f }, { 15.24f, 14.47f }, { 7, 14.47f } },
    // a
    { { 24.77f, 14.47f }, { 22.59f, 14.47f }, { 22.27f, 13.84f }, { 21.19f, 14.64f, true }, { 20.45f, 14.77f, true }, { 19.63f, 14.77f }, { 17.74f, 14.77f, true }, { 16.17f, 13.44f, true }, { 16.17f, 11.84f }, { 16.17f, 11.28f, true }, { 17.77f, 9.85f, true }, { 20.74f, 10.18f, true }, { 22.27f, 9.44f }, { 22.27f, 9.38f, true }, { 21.58f, 8.46f, true }, { 20.51f, 8.46f }, { 19.27f, 8.46f, true }, { 19.02f, 9.47f }, { 16.49f, 9.47f }, { 17.06f, 8.08f, true }, { 18.22f, 6.92f, true }, { 20.76f, 6.92f }, { 22.95f, 6.92f, true }, { 24.77f, 8, true }, { 24.77f, 9.29f } },
    { { 22.27f, 10.97f }, { 20.98f, 11.52f, true }, { 18.95f, 11.54f, true }, { 18.95f, 12.92f, true }, { 19.81f, 12.92f, true }, { 22.27f, 12.92f, true } },
    // p
    { { 26.52f, 7.27f }, { 28.97f, 7.27f }, { 28.97f, 7.65f }, { 29.94f, 7.15f, true }, { 30.5f, 6.92f, true }, { 31.19f, 6.92f }, { 33.2f, 6.92f, true }, { 35.29f, 8.92f, true }, { 35.29f, 10.84f }, { 35.29f, 12.77f, true }, { 33.2f, 14.77f, true }, { 31.19f, 14.77f }, { 30.5f, 14.77f, true }, { 29.94f, 14.64f, true }, { 29.02f, 13.82f }, { 29.02f, 17 }, { 26.52f, 17 } },
    { { 32.84f, 10.13f, true }, { 31.64f, 8.95f, true }, { 30.12f, 8.95f, true }, { 28.93f, 10.13f, true }, { 28.93f, 11.62f, true }, { 30.12f, 12.8f, true }, { 31.64f, 12.8f, true }, { 32.84f, 11.62f, true } },
};

// Best Lap's two letters that those labels lack, in its picture's texels; its others, and Last Lap's, are theirs moved
const std::vector<Contour> kBest{
    // B
    { { 4.29f, 5.22f }, { 9.77f, 5.22f }, { 12.03f, 5.22f, true }, { 13.81f, 6.24f, true }, { 13.81f, 7.55f }, { 13.81f, 9.18f, true }, { 12.85f, 9.73f }, { 14.09f, 9.67f, true }, { 14.09f, 11.95f }, { 14.09f, 13.66f, true }, { 12.32f, 15, true }, { 10.07f, 15 }, { 4.29f, 15 } },
    { { 6.83f, 7.27f }, { 6.83f, 8.85f }, { 9.47f, 8.85f }, { 10.48f, 8.85f, true }, { 11.27f, 8.5f, true }, { 11.27f, 8.06f }, { 11.27f, 7.62f, true }, { 10.48f, 7.27f, true }, { 9.47f, 7.27f } },
    { { 6.83f, 10.9f }, { 6.83f, 12.95f }, { 9.67f, 12.95f }, { 10.72f, 12.95f, true }, { 11.55f, 12.5f, true }, { 11.55f, 11.93f }, { 11.55f, 11.35f, true }, { 10.72f, 10.9f, true }, { 9.67f, 10.9f } },
    // e
    { { 18.34f, 11.75f }, { 18.34f, 12.7f, true }, { 19.15f, 13.45f, true }, { 20.18f, 13.45f }, { 20.84f, 13.45f, true }, { 21.36f, 13.17f, true }, { 21.36f, 12.8f }, { 24.21f, 12.8f }, { 24.21f, 14.17f, true }, { 22.39f, 15.25f, true }, { 20.08f, 15.25f }, { 17.68f, 15.25f, true }, { 15.8f, 13.48f, true }, { 15.8f, 11.22f }, { 15.8f, 8.97f, true }, { 17.68f, 7.2f, true }, { 20.08f, 7.2f }, { 22.48f, 7.2f, true }, { 24.36f, 8.97f, true }, { 24.36f, 11.22f }, { 24.36f, 11.75f } },
    { { 18.34f, 10.33f }, { 21.82f, 10.33f }, { 21.82f, 9.63f, true }, { 21.05f, 9.07f, true }, { 20.08f, 9.07f }, { 19.1f, 9.07f, true }, { 18.34f, 9.63f, true }, { 18.34f, 10.33f } },
};
// `count` of a label's contours from `first` on, moved
struct Moved { const std::vector<Contour>& from; int first, count; float dx, dy; };
std::vector<Contour> Letters(std::vector<Contour> out, std::initializer_list<Moved> moved)
{
    for (const Moved& m : moved)
        for (int i = 0; i < m.count; i++)
        {
            out.push_back(m.from[m.first + i]);
            for (Node& n : out.back())
                n.x += m.dx, n.y += m.dy;
        }
    return out;
}

// The small lettering's digits and signs that times use (one tall picture with every letter), in each one's texels.
struct Sign { int x, y, w, h; std::vector<Contour> shape; }; // the part of the picture the game cuts it from
const Sign kSigns[] = {
    // 0
    { 46, 295, 14, 15, { { { 12.31f, 10.53f, true }, { 9.46f, 13.78f, true }, { 4.41f, 13.78f, true }, { 1.57f, 10.53f, true }, { 1.57f, 4.78f, true }, { 4.41f, 1.53f, true }, { 9.46f, 1.53f, true }, { 12.31f, 4.78f, true } },
                         { { 9.56f, 5.72f, true }, { 8.22f, 3.7f, true }, { 5.65f, 3.7f, true }, { 4.31f, 5.72f, true }, { 4.31f, 9.59f, true }, { 5.65f, 11.61f, true }, { 8.22f, 11.61f, true }, { 9.56f, 9.59f, true } } } },
    // 1
    { 118, 370, 8, 15, { { { 5.07f, 1.6f }, { 6.81f, 1.6f }, { 6.81f, 13.7f }, { 4.17f, 13.7f }, { 4.17f, 5.56f }, { 0.99f, 5.56f }, { 0.99f, 3.39f }, { 4.67f, 3.39f, true } } } },
    // 2
    { 60, 343, 13, 15, { { { 1.98f, 5.81f }, { 1.98f, 3.59f, true }, { 4.39f, 1.53f, true }, { 7, 1.53f }, { 9.6f, 1.53f, true }, { 12.01f, 3.29f, true }, { 12.01f, 5.2f }, { 12.01f, 7.4f, true }, { 9.14f, 8.78f, true }, { 6.61f, 10.15f, true }, { 5.51f, 11.53f }, { 12.01f, 11.53f }, { 12.01f, 13.7f }, { 1.52f, 13.7f }, { 1.99f, 10.53f, true }, { 4.85f, 8.1f, true }, { 9.37f, 6.29f, true }, { 9.37f, 5.2f }, { 9.37f, 4.44f, true }, { 8.21f, 3.7f, true }, { 7, 3.7f }, { 5.79f, 3.7f, true }, { 4.63f, 4.73f, true }, { 4.63f, 5.81f } } } },
    // 3
    { 31, 293, 14, 15, { { { 1.91f, 5.58f }, { 1.91f, 3.47f, true }, { 4.39f, 1.53f, true }, { 7.09f, 1.53f }, { 9.52f, 1.53f, true }, { 11.76f, 2.88f, true }, { 11.76f, 4.35f }, { 11.76f, 6.31f, true }, { 10.4f, 7.08f }, { 12.09f, 7.76f, true }, { 12.09f, 9.12f }, { 12.09f, 11.54f, true }, { 9.69f, 13.78f, true }, { 7.09f, 13.78f }, { 4.23f, 13.78f, true }, { 1.59f, 11.43f, true }, { 1.59f, 8.89f }, { 4.24f, 8.89f }, { 4.24f, 10.28f, true }, { 5.64f, 11.61f, true }, { 7.09f, 11.61f }, { 8.29f, 11.61f, true }, { 9.44f, 10.39f, true }, { 9.44f, 9.12f }, { 9.44f, 8.68f, true }, { 8.58f, 8.26f, true }, { 7.69f, 8.26f }, { 5.5f, 8.26f }, { 5.5f, 6.09f }, { 7.69f, 6.09f }, { 8.42f, 6.09f, true }, { 9.12f, 5.34f, true }, { 9.12f, 4.55f }, { 9.12f, 4.12f, true }, { 8.12f, 3.7f, true }, { 7.09f, 3.7f }, { 5.79f, 3.7f, true }, { 4.55f, 4.62f, true }, { 4.55f, 5.58f } } } },
    // 4
    { 16, 292, 14, 15, { { { 7.51f, 1.49f }, { 10.42f, 1.49f }, { 10.42f, 9.31f }, { 12.17f, 9.31f }, { 12.17f, 11.48f }, { 10.42f, 11.48f }, { 10.42f, 13.7f }, { 7.77f, 13.7f }, { 7.77f, 11.48f }, { 1.43f, 11.48f }, { 1.43f, 9.31f } },
                         { { 7.77f, 3.96f }, { 4.43f, 9.31f }, { 7.77f, 9.31f } } } },
    // 5
    { 1, 288, 14, 15, { { { 3.12f, 1.7f }, { 11.48f, 1.7f }, { 11.48f, 3.87f }, { 4.89f, 3.87f }, { 4.79f, 6.22f }, { 5.83f, 5.27f, true }, { 6.74f, 5.27f }, { 9.5f, 5.27f, true }, { 12.04f, 7.16f, true }, { 12.04f, 9.22f }, { 12.04f, 11.59f, true }, { 9.61f, 13.78f, true }, { 6.98f, 13.78f }, { 4.35f, 13.78f, true }, { 1.91f, 11.87f, true }, { 1.91f, 9.8f }, { 4.56f, 9.8f }, { 4.56f, 10.72f, true }, { 5.75f, 11.61f, true }, { 6.98f, 11.61f }, { 8.21f, 11.61f, true }, { 9.39f, 10.44f, true }, { 9.39f, 9.22f }, { 9.39f, 8.31f, true }, { 8.21f, 7.44f, true }, { 6.98f, 7.44f }, { 5.14f, 7.44f, true }, { 4.26f, 8.2f }, { 1.9f, 8.2f } } } },
    // 6
    { 106, 280, 14, 15, { { { 9.2f, 4.95f }, { 9.2f, 4.31f, true }, { 8.14f, 3.7f, true }, { 7.04f, 3.7f }, { 5.66f, 3.7f, true }, { 4.34f, 5.22f, true }, { 4.34f, 6.8f }, { 4.92f, 5.5f, true }, { 7.32f, 5.5f }, { 9.77f, 5.5f, true }, { 12.04f, 7.19f, true }, { 12.04f, 9.02f }, { 12.04f, 11.49f, true }, { 9.58f, 13.78f, true }, { 6.92f, 13.78f }, { 4.25f, 13.78f, true }, { 1.79f, 11.13f, true }, { 1.79f, 7.46f }, { 1.79f, 4.38f, true }, { 4.31f, 1.53f, true }, { 7.04f, 1.53f }, { 9.54f, 1.53f, true }, { 11.85f, 3.17f, true }, { 11.85f, 4.95f } },
                         { { 9.39f, 8.62f, true }, { 8.13f, 7.57f, true }, { 5.7f, 7.57f, true }, { 4.44f, 8.62f, true }, { 4.44f, 10.65f, true }, { 5.7f, 11.71f, true }, { 8.13f, 11.71f, true }, { 9.39f, 10.65f, true } } } },
    // 7
    { 29, 341, 13, 15, { { { 1.72f, 1.7f }, { 12.01f, 1.7f }, { 12.01f, 4.18f }, { 7.55f, 8.52f, true }, { 6.73f, 13.7f }, { 3.46f, 13.7f }, { 4.26f, 8.65f, true }, { 9.3f, 3.92f }, { 1.72f, 3.92f } } } },
    // 8
    { 63, 280, 14, 15, { { { 11.8f, 6.16f, true }, { 9.19f, 7.83f, true }, { 4.57f, 7.83f, true }, { 1.97f, 6.16f, true }, { 1.97f, 3.2f, true }, { 4.57f, 1.53f, true }, { 9.19f, 1.53f, true }, { 11.8f, 3.2f, true } },
                         { { 12.1f, 11.67f, true }, { 9.33f, 13.78f, true }, { 4.43f, 13.78f, true }, { 1.67f, 11.67f, true }, { 1.67f, 7.92f, true }, { 4.43f, 5.81f, true }, { 9.33f, 5.81f, true }, { 12.1f, 7.92f, true } },
                         { { 9.15f, 4.25f, true }, { 8, 3.7f, true }, { 5.77f, 3.7f, true }, { 4.61f, 4.25f, true }, { 4.61f, 5.3f, true }, { 5.77f, 5.84f, true }, { 8, 5.84f, true }, { 9.15f, 5.3f, true } },
                         { { 9.45f, 8.93f, true }, { 8.14f, 8.01f, true }, { 5.62f, 8.01f, true }, { 4.31f, 8.93f, true }, { 4.31f, 10.69f, true }, { 5.62f, 11.61f, true }, { 8.14f, 11.61f, true }, { 9.45f, 10.69f, true } } } },
    // 9
    { 91, 279, 14, 15, { { { 4.72f, 9.89f }, { 4.72f, 10.77f, true }, { 5.48f, 11.61f, true }, { 6.28f, 11.61f }, { 7.91f, 11.61f, true }, { 9.49f, 9.76f, true }, { 9.49f, 7.82f }, { 9.34f, 9.4f, true }, { 6.45f, 9.4f }, { 3.95f, 9.4f, true }, { 1.65f, 7.58f, true }, { 1.65f, 5.6f }, { 1.65f, 3.49f, true }, { 4.15f, 1.53f, true }, { 6.85f, 1.53f }, { 9.54f, 1.53f, true }, { 12.04f, 4.03f, true }, { 12.04f, 7.49f }, { 12.04f, 10.76f, true }, { 9.27f, 13.78f, true }, { 6.28f, 13.78f }, { 4.09f, 13.78f, true }, { 2.08f, 11.91f, true }, { 2.08f, 9.89f } },
                         { { 4.3f, 6.38f, true }, { 5.6f, 7.33f, true }, { 8.09f, 7.33f, true }, { 9.39f, 6.38f, true }, { 9.39f, 4.55f, true }, { 8.09f, 3.6f, true }, { 5.6f, 3.6f, true }, { 4.3f, 4.55f, true } } } },
    // '
    { 122, 73, 4, 8, { { { 1.05f, 1.37f }, { 2.8f, 1.37f }, { 2.8f, 6.8f }, { 1.05f, 6.8f } } } },
    // -
    { 41, 475, 11, 5, { { { 1.55f, 1.37f }, { 10, 1.37f }, { 10, 3.63f }, { 1.55f, 3.63f } } } },
    // .
    { 1, 481, 6, 5, { { { 1.37f, 1.37f }, { 4.28f, 1.37f }, { 4.28f, 4 }, { 1.37f, 4 } } } },
    // +
    { 47, 438, 12, 11, { { { 4.95f, 1.72f }, { 7.05f, 1.72f }, { 7.05f, 4.85f }, { 10.28f, 4.85f }, { 10.28f, 6.85f }, { 7.05f, 6.85f }, { 7.05f, 10 }, { 4.95f, 10 }, { 4.95f, 6.85f }, { 1.72f, 6.85f }, { 1.72f, 4.85f }, { 4.95f, 4.85f } } } },
    // T
    { 90, 312, 14, 14, { { { 1.22f, 1.37f }, { 12.6f, 1.37f }, { 12.6f, 3.63f }, { 8.28f, 3.63f }, { 8.28f, 13 }, { 5.37f, 13 }, { 5.37f, 3.63f }, { 1.22f, 3.63f } } } },
};

// ---- the cockpit view's dials: a panel with both dials' glass and the arcs between them, a face for each scale, and the
// counters. (The needles and the red zone are the game's own triangles.)

// The faces' digits, their left and top at 0, 0; next: how far the one after is. They are drawn a little wider or narrower
constexpr float kDialPen = 1.15f, kDialPenX = 1.21f;
constexpr Box kDialLine{ -0.6f, 0.14f, 8, 6.21f };
struct Digit { float next; std::vector<Stroke> strokes; };
const Digit kDialDigits[] = {
    { 7.58f, { { { { 0.95f, 3.18f }, { 0.95f, 0.71f, 1.21f }, { 6.14f, 0.71f, 1.21f }, { 6.14f, 5.64f, 1.21f }, { 0.95f, 5.64f, 1.21f }, { 0.95f, 3.18f } }, kDialLine } } },
    { 4.52f, { { { { 2.3f, 0.14f }, { 2.3f, 6.21f } }, kDialLine }, { { { 2.3f, 0.51f }, { -0.27f, 2.72f } }, kDialLine } } },
    { 7, { { { { 0.74f, 2.66f }, { 0.74f, 0.71f, 1.21f }, { 5.77f, 0.71f, 1.21f }, { 5.77f, 3.55f, 1.21f }, { 0.74f, 3.55f, 1.21f }, { 0.74f, 6.21f } }, kDialLine },
           { { { 0.14f, 5.64f }, { 6.41f, 5.64f } }, kDialLine } } },
    { 7.28f, { { { { 0.9f, 1.76f }, { 0.9f, 0.71f, 1.21f }, { 5.92f, 0.71f, 1.21f }, { 5.92f, 3.1f, 1.21f }, { 2.4f, 3.1f } }, kDialLine },
               { { { 2.4f, 3.1f }, { 6.07f, 3.1f, 1.21f }, { 6.07f, 5.64f, 1.21f }, { 0.74f, 5.64f, 1.21f }, { 0.74f, 4.43f } }, kDialLine } } },
    { 6.97f, { { { { 5, 0.14f }, { 5, 6.21f } }, kDialLine }, { { { 5.2f, 0.03f }, { 0.2f, 4.46f } }, { -0.6f, 0.14f, 5, 5.03f } }, { { { 0, 4.46f }, { 6.48f, 4.46f } }, kDialLine } } },
    { 7.11f, { { { { 0.52f, 0.71f }, { 6.27f, 0.71f } }, kDialLine }, { { { 1.12f, 0.14f }, { 1.12f, 3.02f } }, kDialLine },
               { { { 0.52f, 2.45f }, { 6.17f, 2.45f, 1.21f }, { 6.17f, 5.64f, 1.21f }, { 1.12f, 5.64f, 1.21f }, { 1.12f, 4.4f } }, kDialLine } } },
    { 7.21f, { { { { 0.78f, 3.64f }, { 0.78f, 2.95f, 1.21f }, { 5.86f, 2.95f, 1.21f }, { 5.86f, 5.64f, 1.21f }, { 0.78f, 5.64f, 1.21f }, { 0.78f, 3.64f } }, kDialLine },
               { { { 0.78f, 3.64f }, { 0.78f, 0.71f, 1.21f }, { 5.86f, 0.71f, 1.21f }, { 5.86f, 1.78f } }, kDialLine } } },
    { 7.49f, { { { { 0.1f, 0.71f }, { 6.24f, 0.71f, 0.2f }, { 6.24f, 1.2f, 0.2f }, { 1.13f, 7 } }, kDialLine } } },
    { 7.33f, { { { { 3.53f, 3.07f }, { 0.98f, 3.07f, 1.21f }, { 0.98f, 0.71f, 1.21f }, { 6.08f, 0.71f, 1.21f }, { 6.08f, 3.07f, 1.21f }, { 3.53f, 3.07f } }, kDialLine },
               { { { 3.53f, 3.07f }, { 0.92f, 3.07f, 1.21f }, { 0.92f, 5.64f, 1.21f }, { 6.14f, 5.64f, 1.21f }, { 6.14f, 3.07f, 1.21f }, { 3.53f, 3.07f } }, kDialLine } } },
    { 7.05f, { { { { 5.91f, 2.71f }, { 5.91f, 3.44f, 1.21f }, { 0.92f, 3.44f, 1.21f }, { 0.92f, 0.71f, 1.21f }, { 5.91f, 0.71f, 1.21f }, { 5.91f, 2.71f } }, kDialLine },
               { { { 5.91f, 2.71f }, { 5.91f, 5.64f, 1.21f }, { 0.92f, 5.64f, 1.21f }, { 0.92f, 4.44f } }, kDialLine } } },
};
// A face: its middle (all at kDialY), where its ticks begin (degrees from straight up; they go 220 round), how many parts
// they make, how many of those are between two numbers, and the numbers
constexpr float kDialY = 63.78f;
struct Number { const char* text; float x, y; };
struct Dial { float middle, from; int parts, each; std::vector<Number> numbers; };
const Dial kDials[] = {
    { 63.22f, -96, 8, 2, { { "2", 71.2f, 12.65f }, { "1", 29.25f, 22.96f }, { "3", 104.49f, 43.63f }, { "0", 11.04f, 65.2f }, { "4", 99.38f, 87.15f } } }, // to 4000 rpm
    { 63.22f, -96, 20, 4, { { "2", 52.43f, 11.32f }, { "3", 86.88f, 20.48f }, { "1", 22.49f, 30.11f }, { "4", 107.65f, 51.9f }, { "0", 10.31f, 65.2f }, { "5", 99.75f, 87.18f } } }, // to 5000 rpm
    { 63.22f, -96, 20, 4, { { "3", 52.22f, 11.32f }, { "4", 87.67f, 20.19f }, { "2", 21.07f, 30.15f }, { "5", 107.53f, 51.58f }, { "1", 11.51f, 65.11f }, { "6", 100.46f, 87.38f } } }, // to 6000 rpm
    { 63.22f, -96, 28, 4, { { "3", 57.21f, 10.57f }, { "4", 83.12f, 17.71f }, { "2", 33.01f, 19.33f }, { "5", 101.7f, 36.43f }, { "1", 16.51f, 39.42f }, { "6", 108.33f, 63.36f }, { "0", 10.31f, 65.2f }, { "7", 100.56f, 88.19f } } }, // to 7000 rpm
    { 63.22f, -96, 28, 4, { { "4", 57.42f, 10.58f }, { "5", 82.95f, 17.45f }, { "3", 32.57f, 19.07f }, { "6", 102.62f, 36.64f }, { "2", 14.79f, 38.9f }, { "7", 108.68f, 63.32f }, { "1", 11.51f, 65.12f }, { "8", 100.14f, 87.4f } } }, // to 8000 rpm
    { 63.22f, -96, 32, 4, { { "4", 47.53f, 11.58f }, { "5", 70.73f, 12.44f }, { "3", 27.31f, 22.8f }, { "6", 91.61f, 23.6f }, { "2", 13.76f, 41.58f }, { "7", 105.19f, 42.96f }, { "1", 11.49f, 65.14f }, { "8", 108.4f, 65.61f }, { "9", 100.24f, 87.41f } } }, // to 9000 rpm
    { 63.22f, -96, 40, 8, { { "4", 52.14f, 11.35f }, { "6", 87.11f, 20.72f }, { "2", 21.38f, 29.84f }, { "8", 106.6f, 51.3f }, { "0", 10.84f, 65.46f }, { "10", 96.22f, 86.28f } } }, // to 10000 rpm
    { 63.22f, -96, 40, 8, { { "6", 52.38f, 11.33f }, { "8", 87.04f, 20.43f }, { "4", 20.15f, 29.36f }, { "10", 102.96f, 52.16f }, { "2", 10.7f, 65.44f }, { "12", 96.42f, 86.22f } } }, // to 12000 rpm
    { 63.22f, -96, 64, 8, { { "8", 47.54f, 11.57f }, { "10", 68.93f, 12.44f }, { "6", 27.39f, 22.78f }, { "12", 88.43f, 24.19f }, { "4", 12.88f, 42.23f }, { "14", 100.92f, 42.47f }, { "2", 10.68f, 65.44f }, { "16", 103.83f, 65.58f }, { "18", 95.98f, 87.12f } } }, // to 18000 rpm
    { 66.8f, -124, 32, 4, { { "80", 47.75f, 14.14f }, { "100", 68.49f, 14.15f }, { "60", 30.1f, 23.77f }, { "120", 85.36f, 23.97f }, { "40", 16.5f, 42.18f }, { "140", 98.09f, 42.41f }, { "160", 101.4f, 65.46f }, { "20", 14.21f, 65.65f }, { "0", 23.86f, 87.02f } } }, // to 160 (mph or km/h)
    { 66.8f, -124, 32, 4, { { "40", 48.35f, 14.08f }, { "50", 70.97f, 14.15f }, { "30", 30.61f, 23.77f }, { "60", 88.46f, 23.67f }, { "20", 18.2f, 42.16f }, { "70", 101.41f, 42.51f }, { "80", 104.56f, 65.45f }, { "10", 15.3f, 65.69f }, { "0", 23.87f, 87.02f } } }, // to 80 (mph or km/h)
    { 66.8f, -124, 32, 4, { { "120", 46.86f, 14.08f }, { "150", 68.87f, 14.16f }, { "90", 30.12f, 23.75f }, { "180", 85.39f, 23.98f }, { "60", 16.34f, 42.19f }, { "2", 96.42f, 42.38f }, { "10", 104.86f, 42.43f }, { "240", 99.52f, 65.44f }, { "30", 13.96f, 65.69f }, { "0", 23.87f, 87.02f } } }, // to 240 (mph or km/h)
    { 66.8f, -124, 32, 4, { { "160", 45.37f, 14.16f }, { "200", 66.81f, 14.09f }, { "120", 28.73f, 23.73f }, { "240", 84.62f, 23.97f }, { "80", 16.74f, 42.19f }, { "280", 95.9f, 42.43f }, { "320", 99.29f, 65.43f }, { "40", 13.6f, 65.66f }, { "0", 23.85f, 87.02f } } }, // to 320 (mph or km/h)
};
// the mark on the speedometers
const std::vector<Contour> kDialLogo{
    { { 67.85f, 33.27f }, { 66.95f, 36.15f }, { 63.1f, 35.9f, true }, { 60.6f, 38.6f, true }, { 60.1f, 41.4f, true }, { 62.45f, 42.85f }, { 60.2f, 42.95f, true }, { 59.15f, 40.1f, true }, { 59.15f, 37.1f, true }, { 62, 33.27f, true }, { 65.6f, 33.27f } },
    { { 69.9f, 33.27f }, { 73.95f, 33.27f }, { 72.95f, 36.5f }, { 69.4f, 36.5f }, { 67.95f, 41.5f }, { 65.2f, 41.5f }, { 66.95f, 35.9f }, { 69.1f, 35.9f } },
    { { 63.55f, 38 }, { 66.1f, 38 }, { 65.05f, 41.5f }, { 62.45f, 41.5f } },
};
// the turbo on the boost dial: the wheel in its housing
const std::vector<Stroke> kTurbo{
    { { { 35.7f, 13.5f }, { 45, 13.5f, 3.6f }, { 45, 20.75f } }, { 0, 0, 54, 54 } },
    { { { 36.5f, 14.9f }, { 36.5f, 21.6f, 3.6f }, { 39.4f, 21.6f } }, { 0, 0, 54, 54 } },
};

// the strokes' points with the corners' arcs worked out, x scaled
std::vector<Point> Flatten(const Stroke& s, float sx)
{
    std::vector<Point> in = s.p, out;
    for (Point& p : in)
        p.x *= sx;
    for (size_t i = 0; i < in.size(); i++)
    {
        const Point p = in[i];
        if (i == 0 || i + 1 == in.size() || p.r <= 0)
        {
            out.push_back(p);
            continue;
        }
        float ax = in[i - 1].x - p.x, ay = in[i - 1].y - p.y, bx = in[i + 1].x - p.x, by = in[i + 1].y - p.y;
        const float la = std::hypot(ax, ay), lb = std::hypot(bx, by);
        ax /= la, ay /= la, bx /= lb, by /= lb;
        const float half = 0.5f * std::acos(std::clamp(ax * bx + ay * by, -1.0f, 1.0f));
        const float along = std::min({ p.r / std::tan(half), la, lb }), r = along * std::tan(half);
        const float mx = ax + bx, my = ay + by, ml = std::hypot(mx, my), d = r / std::sin(half);
        const float cx = p.x + mx / ml * d, cy = p.y + my / ml * d;
        const float a0 = std::atan2(p.y + ay * along - cy, p.x + ax * along - cx);
        const float turn = std::remainder(std::atan2(p.y + by * along - cy, p.x + bx * along - cx) - a0, 6.2831853f);
        for (int k = 0; k <= 16; k++)
            out.push_back({ cx + r * std::cos(a0 + turn * k / 16), cy + r * std::sin(a0 + turn * k / 16) });
    }
    return out;
}

float Outside(const Box& b, float x, float y) { return std::max({ b.x0 - x, x - b.x1, b.y0 - y, y - b.y1 }); }
float Coverage(float outside) { return std::clamp(0.5f - outside * N, 0.0f, 1.0f); }

// strokes over a w x h part: how much of each of its N x N finer texels they cover
std::vector<float> Draw(const std::vector<Stroke>& strokes, float pen, float penX, int w, int h)
{
    std::vector<float> out(size_t(w) * N * h * N, 0.0f);
    const float sx = pen / penX; // (an upright line penX wide: drawn pen wide in a picture this much narrower)
    const float reach = pen / 2 + 1.0f / N;
    for (const Stroke& s : strokes)
    {
        const std::vector<Point> p = Flatten(s, sx);
        for (size_t i = 0; i + 1 < p.size(); i++)
        {
            const Point a = p[i], b = p[i + 1];
            const float l = std::hypot(b.x - a.x, b.y - a.y);
            if (l < 1e-5f)
                continue;
            const float lx = (b.x - a.x) / l, ly = (b.y - a.y) / l;
            // only the finer texels this piece can reach
            const int x0 = std::max(0, int(std::floor((std::min(a.x, b.x) - reach) / sx * N))), x1 = std::min(w * N, int(std::ceil((std::max(a.x, b.x) + reach) / sx * N)));
            const int y0 = std::max(0, int(std::floor((std::min(a.y, b.y) - reach) * N))), y1 = std::min(h * N, int(std::ceil((std::max(a.y, b.y) + reach) * N)));
            for (int y = y0; y < y1; y++)
                for (int x = x0; x < x1; x++)
                {
                    float& o = out[size_t(y) * w * N + x];
                    if (o >= 1)
                        continue;
                    const float tx = (float(x) + 0.5f) / N, ty = (float(y) + 0.5f) / N, dx = tx * sx - a.x, dy = ty - a.y;
                    const float u = dx * lx + dy * ly, v = std::fabs(dx * ly - dy * lx), before = std::max(-u, 0.0f), after = std::max(u - l, 0.0f), past = before + after;
                    float d = v - pen / 2;
                    if ((i == 0 && before > 0) || (i + 2 == p.size() && after > 0))
                        d = std::max(d, past); // an end: cut square
                    else if (past > 0)
                        d = std::sqrt(v * v + past * past) - pen / 2; // a joint: round
                    o = std::max(o, Coverage(std::max(d, Outside(s.clip, tx, ty))));
                }
        }
    }
    return out;
}

// The banners' letters (FINISH, START, the count before it; one tall picture), each stood upright in its part's texels:
// the picture leans them by kLean
constexpr float kLean = 4.0f / 13;
const Sign kBannerLetters[] = {
    // A
    { 1, 539, 41, 51, { { { 28.3f, 1 }, { 38.92f, 1 }, { 51.59f, 48.69f }, { 40.77f, 48.69f }, { 39, 40.68f }, { 27.81f, 40.68f }, { 25.89f, 48.69f }, { 16.01f, 48.69f } }, { { 29.42f, 33.64f }, { 37.42f, 33.64f }, { 33.08f, 12.47f } } } },
    // C
    { 46, 438, 42, 53, { { { 40.21f, 10.81f }, { 37.84f, 10.05f, true }, { 37.1f, 10.05f }, { 29.92f, 10.05f, true }, { 22.33f, 18.81f, true }, { 22.33f, 25.33f }, { 22.33f, 32.42f, true }, { 30.38f, 41.02f, true }, { 34.73f, 41.02f }, { 38.97f, 41.02f, true }, { 40.22f, 40.7f }, { 40.22f, 49.44f }, { 38.97f, 50.07f, true }, { 33.76f, 50.07f }, { 27.28f, 50.07f, true }, { 16.45f, 43.04f, true }, { 10.7f, 31.99f, true }, { 10.7f, 25.42f }, { 10.7f, 15.89f, true }, { 24.21f, 1.04f, true }, { 36, 1.04f }, { 36.89f, 1.04f, true }, { 40.21f, 2.23f } } } },
    // D
    { 47, 282, 45, 51, { { { 15.58f, 1 }, { 28.65f, 1 }, { 36.95f, 1, true }, { 48.59f, 13.03f, true }, { 48.59f, 25.25f }, { 48.59f, 36.56f, true }, { 37.03f, 48.69f, true }, { 25.6f, 48.69f }, { 15.58f, 48.69f } }, { { 26.43f, 40.04f }, { 28.76f, 40.04f }, { 31.92f, 40.04f, true }, { 37.64f, 31.37f, true }, { 37.64f, 25.41f }, { 37.64f, 18.14f, true }, { 31.74f, 9.22f, true }, { 26.87f, 9.22f }, { 26.43f, 9.22f } } } },
    // E
    { 45, 492, 41, 51, { { { 16.4f, 1 }, { 38.28f, 1 }, { 38.28f, 9.66f }, { 27.24f, 9.66f }, { 27.24f, 19.99f }, { 36.99f, 19.99f }, { 36.99f, 29.03f }, { 27.24f, 29.03f }, { 27.24f, 39.99f }, { 38.41f, 39.99f }, { 38.41f, 48.69f }, { 16.4f, 48.69f } } } },
    // F
    { 42, 596, 39, 51, { { { 15.99f, 1 }, { 36.77f, 1 }, { 36.77f, 9.64f }, { 26.02f, 9.64f }, { 26.02f, 20.32f }, { 35.72f, 20.32f }, { 35.72f, 28.98f }, { 26.02f, 28.98f }, { 26.02f, 48.69f }, { 15.99f, 48.69f } } } },
    // G
    { 49, 228, 45, 53, { { { 29.73f, 1.18f }, { 36.24f, 1.18f, true }, { 44.52f, 7.83f, true }, { 45.64f, 12.69f }, { 35.56f, 16.26f }, { 34.99f, 12.57f, true }, { 32.09f, 9.93f, true }, { 30.09f, 9.93f }, { 26.4f, 9.93f, true }, { 22.55f, 18.89f, true }, { 22.55f, 27.2f }, { 22.55f, 33.88f, true }, { 26.34f, 42.12f, true }, { 30.85f, 42.12f }, { 33.36f, 42.12f, true }, { 36.76f, 36.87f, true }, { 36.76f, 32.18f }, { 30.19f, 32.18f }, { 30.19f, 23.33f }, { 47.27f, 23.33f }, { 47.27f, 39.89f, true }, { 37.48f, 51.04f, true }, { 29.9f, 51.04f }, { 27.01f, 51.04f, true }, { 18.47f, 47.59f, true }, { 11.55f, 35.75f, true }, { 11.55f, 26.16f }, { 11.55f, 16.26f, true }, { 18.47f, 4.43f, true }, { 27.01f, 1.18f, true } } } },
    // H
    { 1, 174, 49, 51, { { { 15.74f, 1 }, { 25.78f, 1 }, { 25.78f, 19.96f }, { 36.96f, 19.96f }, { 36.96f, 1 }, { 46.99f, 1 }, { 46.99f, 48.69f }, { 36.96f, 48.69f }, { 36.96f, 28.36f }, { 25.78f, 28.36f }, { 25.78f, 48.69f }, { 15.74f, 48.69f } } } },
    // I
    { 93, 122, 29, 51, { { { 16.37f, 1 }, { 26.4f, 1 }, { 26.4f, 48.69f }, { 16.37f, 48.69f } } } },
    // L
    { 95, 228, 29, 52, { { { 16.19f, 2 }, { 27.05f, 2 }, { 27.05f, 40.98f }, { 38.48f, 40.98f }, { 38.48f, 49.69f }, { 16.19f, 49.69f } } } },
    // M
    { 1, 54, 62, 51, { { { 21.03f, 1 }, { 35.34f, 1 }, { 40.82f, 29.15f }, { 45.31f, 1 }, { 59.98f, 1 }, { 65.66f, 48.69f }, { 54.55f, 48.69f }, { 51.96f, 14.94f }, { 45.35f, 48.69f }, { 36.76f, 48.69f }, { 29.44f, 15.25f }, { 27.91f, 48.69f }, { 16.22f, 48.69f } } } },
    // N
    { 41, 122, 51, 51, { { { 16.01f, 1 }, { 25.66f, 1 }, { 38.62f, 29.62f }, { 38.62f, 1 }, { 48.61f, 1 }, { 48.61f, 48.69f }, { 38.97f, 48.69f }, { 26, 19.86f }, { 26, 48.69f }, { 16.01f, 48.69f } } } },
    // O
    { 51, 174, 47, 53, { { { 30.52f, 0.97f }, { 38.92f, 0.97f, true }, { 49.88f, 13.42f, true }, { 49.88f, 26.38f }, { 49.88f, 37.09f, true }, { 39.85f, 50.27f, true }, { 30.51f, 50.27f }, { 20.65f, 50.27f, true }, { 11.11f, 36.3f, true }, { 11.11f, 25.28f }, { 11.11f, 13.64f, true }, { 21.83f, 0.97f, true } }, { { 26.31f, 9.83f, true }, { 22.7f, 18.78f, true }, { 22.7f, 25.18f }, { 22.7f, 34.92f, true }, { 27.62f, 41.87f, true }, { 30.34f, 41.87f }, { 34.18f, 41.87f, true }, { 38.27f, 32.99f, true }, { 38.27f, 24.53f }, { 38.27f, 19.55f, true }, { 34.74f, 9.83f, true }, { 30.32f, 9.83f } } } },
    // P
    { 1, 279, 45, 51, { { { 15.95f, 1 }, { 29.87f, 1 }, { 37.05f, 1, true }, { 45.91f, 8.11f, true }, { 45.91f, 15.81f }, { 45.91f, 22.04f, true }, { 36.98f, 29.08f, true }, { 31.64f, 29.08f }, { 26.79f, 29.08f }, { 26.79f, 48.69f }, { 15.95f, 48.69f } }, { { 26.79f, 21.57f }, { 27.67f, 21.57f }, { 30.88f, 21.57f, true }, { 35.16f, 18.57f, true }, { 35.16f, 15.07f }, { 35.16f, 14.12f, true }, { 33.37f, 8.94f, true }, { 29.02f, 8.94f }, { 26.79f, 8.94f } } } },
    // R
    { 1, 383, 44, 51, { { { 15.63f, 1 }, { 23.25f, 1 }, { 36.54f, 1, true }, { 44.5f, 8.5f, true }, { 44.5f, 14.1f }, { 44.5f, 19.58f, true }, { 40.22f, 25.48f, true }, { 36.89f, 27.08f }, { 46.01f, 48.69f }, { 35.42f, 48.69f }, { 25.68f, 25.57f }, { 25.68f, 48.69f }, { 15.63f, 48.69f } }, { { 25.68f, 21.9f }, { 28.22f, 21.9f }, { 31.23f, 21.9f, true }, { 34.76f, 17.81f, true }, { 34.76f, 14.93f }, { 34.76f, 11.49f, true }, { 30.77f, 8.65f, true }, { 28.41f, 8.65f }, { 25.68f, 8.65f } } } },
    // S
    { 87, 492, 39, 53, { { { 37.08f, 12.51f }, { 33.12f, 9.45f, true }, { 29.45f, 9.45f }, { 27.9f, 9.45f, true }, { 24.12f, 11.93f, true }, { 24.12f, 14.4f }, { 24.12f, 15.99f, true }, { 26.4f, 19.57f, true }, { 35.6f, 25.28f, true }, { 40.17f, 31.53f, true }, { 40.17f, 35.74f }, { 40.17f, 42.71f, true }, { 32.01f, 50.43f, true }, { 25.65f, 50.43f }, { 19.01f, 50.43f, true }, { 16.27f, 48.25f }, { 16.27f, 39.51f }, { 19.61f, 42.04f, true }, { 24.09f, 42.04f }, { 27.17f, 42.04f, true }, { 30.35f, 38.67f, true }, { 30.35f, 36.59f }, { 30.35f, 33.59f, true }, { 25.21f, 30.26f, true }, { 19.17f, 26.44f, true }, { 14.3f, 20.48f, true }, { 14.3f, 15.71f }, { 14.3f, 9.28f, true }, { 21.51f, 1.56f, true }, { 27.83f, 1.56f }, { 33.92f, 1.56f, true }, { 37.08f, 3.75f } } } },
    // T
    { 89, 438, 37, 51, { { { 7.92f, 1 }, { 34.58f, 1 }, { 34.58f, 9.68f }, { 26.23f, 9.68f }, { 26.23f, 48.69f }, { 16.19f, 48.69f }, { 16.19f, 9.68f }, { 7.92f, 9.68f } } } },
    // U
    { 1, 226, 47, 52, { { { 13.33f, 1 }, { 23.67f, 1 }, { 23.67f, 35.04f }, { 23.67f, 36.09f, true }, { 25.26f, 41.24f, true }, { 29.05f, 41.24f }, { 32, 41.24f, true }, { 34.07f, 37.87f, true }, { 34.07f, 34.15f }, { 34.07f, 1 }, { 44.4f, 1 }, { 44.4f, 36.05f }, { 44.4f, 44.15f, true }, { 35.6f, 49.99f, true }, { 28.8f, 49.99f }, { 22.12f, 49.99f, true }, { 13.33f, 44, true }, { 13.33f, 36.27f } } } },
    // V
    { 47, 334, 44, 51, { { { 1.78f, 1 }, { 13.38f, 1 }, { 22.09f, 31.13f }, { 30.55f, 1 }, { 42.08f, 1 }, { 26.73f, 48.69f }, { 17.97f, 48.69f } } } },
    // W
    { 1, 1, 63, 52, { { { 6.13f, 1 }, { 16.7f, 1 }, { 22.31f, 31.86f }, { 29.05f, 1 }, { 37.36f, 1 }, { 43.78f, 33.35f }, { 49.33f, 1 }, { 60.27f, 1 }, { 49.33f, 48.69f }, { 40.26f, 48.69f }, { 33.52f, 15.54f }, { 25.7f, 48.69f }, { 16.55f, 48.69f } } } },
    // Z
    { 64, 70, 53, 51, { { { 18.2f, 1 }, { 50.58f, 1 }, { 31.75f, 40.01f }, { 49.06f, 40.01f }, { 49.06f, 48.69f }, { 15.79f, 48.69f }, { 34.17f, 10 }, { 18.2f, 10 } } } },
    // 0
    { 1, 643, 39, 51, { { { 26.16f, 1.26f }, { 34.12f, 1.26f, true }, { 42.08f, 15.77f, true }, { 42.08f, 24.44f }, { 42.08f, 34.57f, true }, { 33.9f, 48.72f, true }, { 25.9f, 48.72f }, { 18.33f, 48.72f, true }, { 10.16f, 34.54f, true }, { 10.16f, 25.77f }, { 10.16f, 15.57f, true }, { 18.5f, 1.26f, true } }, { { 22.4f, 8.16f, true }, { 18, 17.8f, true }, { 18, 24.94f }, { 18, 32.79f, true }, { 22.79f, 41.85f, true }, { 26.27f, 41.85f }, { 29.86f, 41.85f, true }, { 34.29f, 32.3f, true }, { 34.29f, 24.7f }, { 34.29f, 19.03f, true }, { 30.16f, 8.16f, true }, { 25.93f, 8.16f } } } },
    // 1
    { 99, 174, 26, 51, { { { 10.07f, 1 }, { 24.17f, 1 }, { 24.17f, 48.69f }, { 16.1f, 48.69f }, { 16.1f, 8.04f }, { 10.07f, 8.04f } } } },
    // 2
    { 1, 435, 44, 51, { { { 15.92f, 15.99f }, { 16.61f, 8.64f, true }, { 24.56f, 1.25f, true }, { 30.52f, 1.25f }, { 37.06f, 1.25f, true }, { 44.99f, 9.7f, true }, { 44.99f, 15.09f }, { 44.99f, 21.23f, true }, { 40.51f, 27.22f }, { 29.74f, 41.95f }, { 45.27f, 41.95f }, { 45.27f, 48.69f }, { 15.78f, 48.69f }, { 31.97f, 27.29f }, { 36.98f, 19.86f, true }, { 36.98f, 16.51f }, { 36.98f, 13.08f, true }, { 33.11f, 8.1f, true }, { 30.14f, 8.1f }, { 27.9f, 8.1f, true }, { 24.37f, 12.73f, true }, { 24.37f, 15.99f } } } },
    // 3
    { 1, 591, 40, 51, { { { 14.65f, 13.33f }, { 15.51f, 7.15f, true }, { 22.88f, 1.27f, true }, { 28.03f, 1.27f }, { 34.49f, 1.27f, true }, { 40.9f, 8.2f, true }, { 40.9f, 13.73f }, { 40.9f, 16.45f, true }, { 38.75f, 21.64f, true }, { 36.29f, 23.35f }, { 39.15f, 24.59f, true }, { 42.42f, 30.24f, true }, { 42.42f, 34.18f }, { 42.42f, 41.18f, true }, { 34.13f, 48.7f, true }, { 27.52f, 48.7f }, { 21.1f, 48.7f, true }, { 13.35f, 40.91f, true }, { 12.74f, 35.03f }, { 20.97f, 35.03f }, { 21.41f, 38.42f, true }, { 25.4f, 41.86f, true }, { 28.13f, 41.86f }, { 30.85f, 41.86f, true }, { 34.67f, 37.18f, true }, { 34.67f, 32.84f }, { 34.67f, 31.1f, true }, { 30.74f, 26.18f, true }, { 26.49f, 26.18f }, { 26.49f, 20.95f }, { 26.57f, 20.95f }, { 29.92f, 20.95f, true }, { 33.36f, 17.18f, true }, { 33.36f, 13.83f }, { 33.36f, 11.67f, true }, { 30.19f, 7.92f, true }, { 27.6f, 7.92f }, { 23.05f, 7.92f, true }, { 22.13f, 13.33f } } } },
    // 4
    { 1, 487, 43, 51, { { { 32.77f, 1 }, { 40.64f, 1 }, { 40.64f, 34.33f }, { 44.71f, 34.33f }, { 44.71f, 40.63f }, { 40.64f, 40.63f }, { 40.64f, 48.69f }, { 33.16f, 48.69f }, { 33.16f, 40.63f }, { 13.52f, 40.63f }, { 13.52f, 36.18f } }, { { 22.14f, 34.34f }, { 33.16f, 34.34f }, { 33.16f, 11.94f } } } },
    // 5
    { 1, 331, 45, 51, { { { 23.21f, 1 }, { 42.3f, 1 }, { 42.3f, 8.06f }, { 28.77f, 8.06f }, { 26.76f, 17.3f }, { 30.05f, 17.3f }, { 36.37f, 17.3f, true }, { 44.04f, 26.3f, true }, { 44.04f, 32.17f }, { 44.04f, 40.22f, true }, { 34.75f, 48.71f, true }, { 28, 48.71f }, { 19.06f, 48.71f, true }, { 14.75f, 43.07f }, { 17, 36.43f }, { 22.01f, 41.9f, true }, { 27.4f, 41.9f }, { 31.09f, 41.9f, true }, { 35.94f, 36.18f, true }, { 35.94f, 32.3f }, { 35.94f, 28.48f, true }, { 30.32f, 22.91f, true }, { 26.52f, 22.91f }, { 21.8f, 22.91f, true }, { 18.29f, 26.27f } } } },
    // 6
    { 43, 544, 41, 51, { { { 29.67f, 0.99f }, { 38.43f, 0.99f }, { 25.87f, 18.87f }, { 29.74f, 18.32f, true }, { 30.42f, 18.32f }, { 36.49f, 18.32f, true }, { 43.58f, 27.03f, true }, { 43.58f, 32.71f }, { 43.58f, 39.85f, true }, { 34.83f, 48.7f, true }, { 27.51f, 48.7f }, { 20.76f, 48.7f, true }, { 12.19f, 40.27f, true }, { 12.19f, 33.66f }, { 12.19f, 26.73f, true }, { 17.87f, 18.19f } }, { { 24.56f, 24.31f, true }, { 19.99f, 29.8f, true }, { 19.99f, 32.75f }, { 19.99f, 36.66f, true }, { 24.38f, 42.34f, true }, { 28.01f, 42.34f }, { 31.11f, 42.34f, true }, { 35.49f, 36.84f, true }, { 35.49f, 33.32f }, { 35.49f, 29.44f, true }, { 30.35f, 24.31f, true }, { 27.6f, 24.31f } } } },
    // 7
    { 46, 386, 44, 51, { { { 10.59f, 1 }, { 42.18f, 1 }, { 25.11f, 48.69f }, { 16.44f, 48.69f }, { 31.29f, 8.08f }, { 10.59f, 8.08f } } } },
    // 8
    { 82, 598, 39, 51, { { { 27.1f, 1.28f }, { 33.31f, 1.28f, true }, { 40.14f, 8.51f, true }, { 40.14f, 12.69f }, { 40.14f, 17.43f, true }, { 36.57f, 22.57f, true }, { 33.61f, 24.06f }, { 37.34f, 25.15f, true }, { 41.5f, 31.2f, true }, { 41.5f, 35.77f }, { 41.5f, 41.43f, true }, { 33.25f, 48.7f, true }, { 27.17f, 48.7f }, { 20.46f, 48.7f, true }, { 12.72f, 41.23f, true }, { 12.72f, 36.49f }, { 12.72f, 31.26f, true }, { 17.22f, 24.94f, true }, { 21.75f, 23.92f }, { 20.37f, 24.94f, true }, { 14.17f, 18.61f, true }, { 14.17f, 13.97f }, { 14.17f, 8.25f, true }, { 21.51f, 1.28f, true } }, { { 25.14f, 7.02f, true }, { 21.34f, 10.68f, true }, { 21.34f, 14.69f }, { 21.34f, 16.57f, true }, { 24.7f, 20.75f, true }, { 27.36f, 20.75f }, { 29.79f, 20.75f, true }, { 32.94f, 16.6f, true }, { 32.94f, 13.96f }, { 32.94f, 10.97f, true }, { 29.29f, 7.02f, true }, { 26.9f, 7.02f } }, { { 24.56f, 27.28f, true }, { 20.77f, 31.51f, true }, { 20.77f, 35.2f }, { 20.77f, 37.58f, true }, { 24.19f, 42.07f, true }, { 27.2f, 42.07f }, { 30.51f, 42.07f, true }, { 33.48f, 37.23f, true }, { 33.48f, 35.48f }, { 33.48f, 31.79f, true }, { 29.81f, 27.28f, true }, { 26.64f, 27.28f } } } },
    // 9
    { 85, 546, 40, 51, { { { 24.32f, 48.69f }, { 15.58f, 48.69f }, { 27.91f, 31.13f }, { 24, 31.69f, true }, { 23.41f, 31.69f }, { 17.28f, 31.69f, true }, { 10.18f, 22.96f, true }, { 10.18f, 17.21f }, { 10.18f, 10.14f, true }, { 18.99f, 1.28f, true }, { 26.26f, 1.28f }, { 33.06f, 1.28f, true }, { 41.59f, 9.83f, true }, { 41.59f, 16.27f }, { 41.59f, 22.97f, true }, { 36.35f, 31.16f } }, { { 22.75f, 7.65f, true }, { 18.28f, 13.07f, true }, { 18.28f, 16.71f }, { 18.28f, 20.58f, true }, { 23.44f, 25.7f, true }, { 26.16f, 25.7f }, { 29.21f, 25.7f, true }, { 33.78f, 20.18f, true }, { 33.78f, 17.15f }, { 33.78f, 13.47f, true }, { 29.49f, 7.65f, true }, { 25.63f, 7.65f } } } },
    // E, accented
    { 1, 106, 39, 67, { { { 20.88f, 17 }, { 41.82f, 17 }, { 41.82f, 25.98f }, { 31.29f, 25.98f }, { 31.29f, 36.37f }, { 40.54f, 36.37f }, { 40.54f, 45.11f }, { 31.29f, 45.11f }, { 31.29f, 55.99f }, { 41.98f, 55.99f }, { 41.98f, 65.04f }, { 20.88f, 65.04f } }, { { 30.54f, 1.13f }, { 37.75f, 4.04f }, { 28.84f, 12.89f }, { 23.98f, 10.39f } } } },
    // O, accented
    { 65, 1, 43, 68, { { { 32.98f, 15.99f }, { 40.9f, 15.99f, true }, { 50.5f, 28.98f, true }, { 50.5f, 41.6f }, { 50.5f, 52.24f, true }, { 41.17f, 65.44f, true }, { 33.03f, 65.44f }, { 25.11f, 65.44f, true }, { 15.58f, 52.57f, true }, { 15.58f, 40.55f }, { 15.58f, 28.75f, true }, { 25.34f, 15.99f, true } }, { { 29.4f, 24.81f, true }, { 26, 33.77f, true }, { 26, 41.22f }, { 26, 47.79f, true }, { 29.5f, 56.85f, true }, { 33, 56.85f }, { 36.08f, 56.85f, true }, { 40.03f, 48.85f, true }, { 40.03f, 40.64f }, { 40.03f, 31.75f, true }, { 36.06f, 24.81f, true }, { 33.18f, 24.81f } }, { { 32.83f, 0.87f }, { 39.56f, 3.89f }, { 31.11f, 12.54f }, { 26.45f, 10.11f } } } },
};

// the contour as straight pieces
std::vector<Point> Flatten(const Contour& c)
{
    const size_t n = c.size();
    std::vector<Point> out;
    const auto mid = [](const Node& a, const Node& b) { return Node{ (a.x + b.x) / 2, (a.y + b.y) / 2 }; };
    for (size_t i = 0; i < n; i++)
    {
        const Node &p = c[i], &before = c[(i + n - 1) % n], &after = c[(i + 1) % n];
        if (!p.control)
        {
            out.push_back({ p.x, p.y });
            continue;
        }
        const Node a = before.control ? mid(before, p) : before, b = after.control ? mid(p, after) : after;
        for (int k = before.control ? 0 : 1; k < 12; k++) // (its start and end come from the points beside it)
        {
            const float t = float(k) / 12, u = 1 - t;
            out.push_back({ u * u * a.x + 2 * u * t * p.x + t * t * b.x, u * u * a.y + 2 * u * t * p.y + t * t * b.y });
        }
    }
    return out;
}

// filled shapes over a w x h part: how much of each of its N x N finer texels they cover
std::vector<float> Cover(const std::vector<Contour>& shapes, int w, int h)
{
    constexpr int kRows = 4; // lines measured to a finer texel
    const int W = w * N, H = h * N;
    std::vector<float> out(size_t(W) * H, 0.0f);
    for (const Contour& c : shapes)
    {
        const std::vector<Point> p = Flatten(c);
        for (size_t i = 0; i < p.size(); i++)
        {
            Point a = p[i], b = p[(i + 1) % p.size()];
            if (a.y == b.y)
                continue;
            const float sign = (a.y < b.y ? 1.0f : -1.0f) / kRows;
            if (a.y > b.y)
                std::swap(a, b);
            const float scale = float(N * kRows);
            const int r0 = std::max(0, int(std::ceil(a.y * scale - 0.5f))), r1 = std::min(H * kRows, int(std::ceil(b.y * scale - 0.5f)));
            for (int r = r0; r < r1; r++)
            {
                // the line's share of every texel right of the edge
                const float x = std::clamp((a.x + (b.x - a.x) * ((float(r) + 0.5f) / scale - a.y) / (b.y - a.y)) * N, 0.0f, float(W));
                float* const row = &out[size_t(r / kRows) * W];
                const int x0 = int(x);
                if (x0 < W)
                    row[x0] += sign * (float(x0 + 1) - x);
                for (int k = x0 + 1; k < W; k++)
                    row[k] += sign;
            }
        }
    }
    for (float& v : out)
        v = std::min(std::fabs(v), 1.0f);
    return out;
}

// a pen: the finer texels round its middle it covers, and how much of each
struct PenTexel { int dx, dy; float cover; };
using Pen = std::vector<PenTexel>;
// an oval rx, ry texels from its middle to its sides; power 2: an ellipse, more: fuller at its diagonals
Pen OvalPen(float rx, float ry, float power)
{
    Pen pen;
    const int w = int(rx * N) + 1, h = int(ry * N) + 1;
    for (int dy = -h; dy <= h; dy++)
        for (int dx = -w; dx <= w; dx++)
        {
            const float out = std::pow(std::pow(std::fabs(float(dx)) / (rx * N), power) + std::pow(std::fabs(float(dy)) / (ry * N), power), 1 / power) - 1;
            if (const float cover = Coverage(out * std::min(rx, ry)); cover > 0)
                pen.push_back({ dx, dy, cover });
        }
    return pen;
}
// a w-wide picture's shapes gone round with the pen
std::vector<float> Widen(const std::vector<float>& in, int w, const Pen& pen)
{
    const int W = w * N, H = int(in.size()) / W;
    std::vector<float> out = in;
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++)
        {
            const float* const at = &in[size_t(y) * W + x];
            // (inside a shape, only its edges reach anything new)
            if (*at <= 0 || (*at >= 1 && x > 0 && x + 1 < W && y > 0 && y + 1 < H && at[-1] >= 1 && at[1] >= 1 && at[-W] >= 1 && at[W] >= 1))
                continue;
            for (const PenTexel& t : pen)
                if (const int ox = x + t.dx, oy = y + t.dy; ox >= 0 && ox < W && oy >= 0 && oy < H)
                    out[size_t(oy) * W + ox] = std::max(out[size_t(oy) * W + ox], *at * t.cover);
        }
    return out;
}

// a w x h box with rounded corners, one texel in from 0, 0
float Rounded(float w, float h, float r, float x, float y)
{
    const float dx = std::fabs(x - 1 - w / 2) - w / 2 + r, dy = std::fabs(y - 1 - h / 2) - h / 2 + r;
    return Coverage(std::hypot(std::max(dx, 0.0f), std::max(dy, 0.0f)) + std::min(std::max(dx, dy), 0.0f) - r);
}

uint32_t Texel(float r, float g, float b, float a)
{
    const auto c = [](float v) { return uint32_t(std::clamp(v, 0.0f, 255.0f) + 0.5f); };
    return c(r) | c(g) << 8 | c(b) << 16 | c(a) << 24;
}
// every finer texel from fn(x, y), in the original's texels
template <class F> void Fill(GsTexture& t, int w, int h, F&& fn)
{
    for (int y = 0; y < h * N; y++)
        for (int x = 0; x < w * N; x++)
            t.pixels[size_t(y) * t.w + x] = fn((float(x) + 0.5f) / N, (float(y) + 0.5f) / N);
}

void Numerals(GsTexture& t)
{
    std::fill(t.pixels.begin(), t.pixels.end(), 0x00FFFFFFu);
    for (const Glyph& g : kNumeralGlyphs)
    {
        const std::vector<float> m = Draw(g.strokes, kPen, g.pen, kCellW, kCellH);
        for (int y = 0; y < kCellH * N; y++)
            for (int x = 0; x < kCellW * N; x++)
                t.pixels[size_t(g.y * N + y) * t.w + g.x * N + x] = Texel(255, 255, 255, 255 * m[size_t(y) * kCellW * N + x]);
    }
}

// the dark panel behind the speed, deeper at the top, with the unit on it
void SpeedPanel(GsTexture& t, const std::vector<Stroke>& unit, float pen)
{
    static const float kShade[24] = { 147, 146, 145, 144, 142, 140, 137, 133, 129, 123, 118, 111, 104, 97, 90, 84, 78, 73, 71, 68, 66, 65, 63, 62 }; // rows 1 to 24
    const std::vector<float> m = Draw(unit, pen, pen, 82, 26);
    Fill(t, 82, 26, [&](float x, float y) {
        const float row = std::clamp(y - 1.5f, 0.0f, 23.0f);
        const int i = std::min(int(row), 22);
        const float back = (kShade[i] + (kShade[i + 1] - kShade[i]) * (row - float(i))) / 255 * Rounded(80, 24, 1.45f, x, y);
        const float ink = m[size_t(y * N) * 82 * N + size_t(x * N)], a = ink + back * (1 - ink);
        const float grey = a > 0 ? 70 * ink / a : 0;
        return Texel(grey, grey, grey, 255 * a);
    });
}

void GearBox(GsTexture& t)
{
    Fill(t, 24, 26, [](float x, float y) { return Texel(148, 182, 225, 128 * Rounded(22, 24, 1.53f, x, y)); });
}

// 40 bars, 28 blue and 12 red
void RevBar(GsTexture& t)
{
    Fill(t, 160, 10, [](float x, float y) {
        const float in = std::fmod(x, 4.0f), a = 255 * Coverage(Outside(Box{ 0.75f, 1, 3, 7.25f }, in, y));
        return x < 112 ? Texel(148, 182, 225, a) : Texel(168, 0, 0, a);
    });
}

void ShiftLamp(GsTexture& t)
{
    Fill(t, 8, 8, [](float x, float y) {
        const float glow = std::max(0.0f, 1 - ((x - 3.6f) * (x - 3.6f) + (y - 3.1f) * (y - 3.1f)) / 8.5f);
        return Texel(251 + 2 * glow, 84 * glow, 0, 255 * Coverage(std::hypot(x - 4, y - 4) - 3.39f));
    });
}

// white on a black edge that also falls one texel down and to the right. It reaches a little past the parts the game
// cuts the numerals from, into the texel between them: see Known::room
void Italics(GsTexture& t)
{
    const std::vector<float> ink = Cover(kItalics, 128, 95);
    Pen fall;
    for (int k = 0; k <= N; k++)
        fall.push_back({ k, k, 1 });
    const std::vector<float> edge = Widen(Widen(ink, 128, fall), 128, OvalPen(1.25f, 1.25f, 2.5f));
    Fill(t, 128, 95, [&](float x, float y) {
        const size_t i = size_t(y * N) * 128 * N + size_t(x * N);
        const float v = 255 * ink[i];
        return Texel(v, v, v, 255 * edge[i]);
    });
}

// the times' digits and signs: white, gone round in black, each in its own part of the tall picture
void SmallLettering(GsTexture& t)
{
    const Pen pen = OvalPen(1.4f, 1.4f, 4);
    for (const Sign& g : kSigns)
    {
        std::vector<Contour> shape = g.shape;
        for (Contour& c : shape)
            for (Node& n : c)
                n.x++, n.y++; // (a texel round it for the edge, which reaches a little past its part: Known::room)
        const int w = g.w + 2, h = g.h + 2;
        const std::vector<float> ink = Cover(shape, w, h), edge = Widen(ink, w, pen);
        for (int y = 0; y < h * N; y++)
            for (int x = 0; x < w * N; x++)
            {
                const size_t i = size_t(y) * w * N + x;
                const int tx = (g.x - 1) * N + x, ty = (g.y - 1) * N + y;
                if (edge[i] > 0 && tx >= 0 && tx < int(t.w) && ty >= 0)
                {
                    const float v = 255 * ink[i];
                    t.pixels[size_t(ty) * t.w + tx] = Texel(v, v, v, 255 * edge[i]);
                }
            }
    }
}

// the banners' letters: white on a black edge that also falls one texel down and to the right
void BannerLettering(GsTexture& t)
{
    constexpr int kOut = N / 2; // the edge reaches this much past a letter's part (Known::room), half way to the next one
    const Pen pen = OvalPen(1.5f, 1.5f, 5);
    Pen fall;
    for (int k = 0; k <= N; k++)
        fall.push_back({ k, k, 1 });
    for (const Sign& g : kBannerLetters)
    {
        std::vector<Contour> shape = g.shape;
        for (Contour& c : shape)
            for (Node& n : c)
                n.x += 1 - kLean * (n.y - 1), n.y++; // (a texel round it, as in SmallLettering)
        const int w = g.w + 2, h = g.h + 2;
        const std::vector<float> ink = Cover(shape, w, h), edge = Widen(Widen(ink, w, fall), w, pen);
        for (int y = N - kOut; y < (h - 1) * N + kOut; y++)
            for (int x = N - kOut; x < (w - 1) * N + kOut; x++)
            {
                const size_t i = size_t(y) * w * N + x;
                const int tx = (g.x - 1) * N + x, ty = (g.y - 1) * N + y;
                if (edge[i] > 0 && tx < int(t.w) && ty < int(t.h))
                {
                    const float v = 255 * ink[i];
                    t.pixels[size_t(ty) * t.w + tx] = Texel(v, v, v, 255 * edge[i]);
                }
            }
    }
}

// the timer's stopwatch: a ring and its hand on a dark disc, the ring open round the hand's tip
void Stopwatch(GsTexture& t)
{
    Fill(t, 24, 24, [](float x, float y) {
        constexpr float kTipX = 6.31f, kTipY = -6.25f, kHub = 1.73f, kTip = 0.69f; // the hand, from the middle; half its widths
        x -= 12, y -= 12;
        const float l = std::hypot(kTipX, kTipY), u = (x * kTipX + y * kTipY) / l, v = std::fabs(x * kTipY - y * kTipX) / l, d = std::hypot(x, y);
        const float side = v - (kHub + (kTip - kHub) * std::clamp(u / l, 0.0f, 1.0f));
        const float hand = std::max(u < 0 ? d - kHub : side, u - l);
        float ring = std::fabs(d - 8) - 0.8f;
        if (u > 0)
            ring = std::max(ring, 1.39f - side);
        const float ink = std::max(Coverage(hand), Coverage(ring)), a = ink + 0.5f * Coverage(d - 10.55f) * (1 - ink), g = a > 0 ? 180 * ink / a : 0;
        return Texel(g, g, g, 255 * a);
    });
}

// near black lettering on a light, see-through edge: rx, ry texels wide, square at the letters' square corners
void Label(GsTexture& t, const std::vector<Contour>& letters, int w, int h, float rx, float ry)
{
    const std::vector<float> ink = Cover(letters, w, h);
    const std::vector<float> edge = Widen(ink, w, OvalPen(rx, ry, 3));
    std::vector<Box> corners;
    for (const Contour& c : letters)
        for (size_t i = 0; i < c.size(); i++)
        {
            const Node &a = c[(i + c.size() - 1) % c.size()], &p = c[i], &b = c[(i + 1) % c.size()];
            if (a.control || p.control || b.control)
                continue;
            const float ux = p.x - a.x, uy = p.y - a.y, vx = b.x - p.x, vy = b.y - p.y;
            if (std::min(std::fabs(ux), std::fabs(uy)) > 0.02f || std::min(std::fabs(vx), std::fabs(vy)) > 0.02f || ux * vy - uy * vx <= 0)
                continue; // (not square, or an inner corner)
            const float ox = p.x + std::copysign(rx, ux - vx), oy = p.y + std::copysign(ry, uy - vy);
            corners.push_back({ std::min(p.x, ox), std::min(p.y, oy), std::max(p.x, ox), std::max(p.y, oy) });
        }
    Fill(t, w, h, [&](float x, float y) {
        const size_t i = size_t(y * N) * w * N + size_t(x * N);
        float e = edge[i];
        for (const Box& b : corners)
            e = std::max(e, Coverage(Outside(b, x, y)));
        const float back = 0.8f * e * (1 - ink[i]), a = ink[i] + back, v = a > 0 ? (13 * ink[i] + 212 * back) / a : 212;
        return Texel(v, v, v, 255 * a);
    });
}

// the black square behind the position, with a thin light frame
void PositionBox(GsTexture& t)
{
    Fill(t, 42, 42, [](float x, float y) {
        const float in = Coverage(Outside(Box{ 3, 3, 39, 39 }, x, y)), back = 0.5f * Coverage(Outside(Box{ 1.5f, 1.5f, 40.5f, 40.5f }, x, y)) * (1 - in), a = in + back;
        const float v = a > 0 ? 212 * back / a : 212;
        return Texel(v, v, v, 255 * a);
    });
}

// a car on the course map: a ball, its light up and left of the middle
void RivalDot(GsTexture& t)
{
    Fill(t, 10, 10, [](float x, float y) {
        const float light = std::exp(-std::pow(std::hypot(x - 4.6f, y - 4.4f) / 2.5f, 3.2f));
        return Texel(80 * light, 34 + 145 * light, 252 - 66 * light, 255 * Coverage(std::hypot(x - 5, y - 5) - 4.13f));
    });
}
// the player's: on a black, half see-through disc (drawn by itself first, under the course; exactly 128 there, as the
// game then draws what is above that)
void OwnDot(GsTexture& t)
{
    Fill(t, 22, 22, [](float x, float y) {
        const float light = std::clamp(146 * std::exp(-std::pow(std::hypot(x - 10.6f, y - 10.45f) / 3.62f, 2.6f)) - 66, 0.0f, 80.0f);
        const float d = std::hypot(x - 11, y - 11), in = Coverage(d - 4.14f);
        return Texel(254 * in, light * in, 0, 128 * Coverage(d - 10.14f) + 127 * in);
    });
}

// how much of a picture that fades from top to bottom is left at y: its values are `step` texels apart, from y = 0.5 + first on
template <size_t K> float Fade(const float (&v)[K], float first, float step, float y)
{
    const float p = std::clamp((y - 0.5f - first) / step, 0.0f, float(K - 1));
    const size_t i = std::min(size_t(p), K - 2);
    return v[i] + (v[i + 1] - v[i]) * (p - float(i));
}
// a colour over what is there (both with their cover in it)
struct Colour { float r, g, b; };
constexpr Colour kBlack{ 0, 0, 0 }, kDialRim{ 123, 123, 123 }, kDialTick{ 70, 72, 74 }, kDialInk{ 128, 122, 135 };
struct Paint
{
    float r = 0, g = 0, b = 0, a = 0;
    void Over(const Colour& c, float cover)
    {
        const float left = 1 - cover;
        r = c.r * cover + r * left, g = c.g * cover + g * left, b = c.b * cover + b * left, a = cover + a * left;
    }
    uint32_t Out() const { const float k = a > 0 ? 1 / a : 0; return Texel(r * k, g * k, b * k, 255 * a); }
};
float Length(float x, float y) { return std::sqrt(x * x + y * y); } // (hypot is many times slower)

// The glass of both dials, dark at the top, each in a light rim that goes as the dark does; between them the gears' and the
// speed's panel, with an arc by each dial (what is in those is drawn over them). Its right half is its left one mirrored
void DialPanel(GsTexture& t)
{
    static const float kGlass[] = { 86, 85.5f, 84.9f, 83.8f, 82, 79.2f, 75.9f, 71.5f, 64.6f, 56.4f, 47, 37, 27, 18.4f, 11.8f, 6.8f, 3.9f, 2.2f, 1, 0 }; // rows 20, 24...
    static const float kMiddle[] = { 0, 1, 3, 7.9f, 15.7f, 26.6f, 38, 48.8f, 57.6f, 64.1f, 68.4f, 71.2f, 72.8f, 73.7f, 74 };                                  // rows 12, 16...
    static const float kRim[] = { 1, 0.97f, 0.83f, 0.63f, 0.42f, 0.2f, 0.07f, 0 };                                                                            // rows 0, 6...
    Fill(t, 168, 102, [](float x, float y) {
        const float d = Length(x - 66.8f, y - 65.75f);
        Paint p;
        p.Over(kBlack, Fade(kGlass, 20, 4, y) / 128 * Coverage(d - 62.93f));
        p.Over(kDialRim, Fade(kRim, 0, 6, y) * std::min(Coverage(d - 64.23f), Coverage(62.93f - d)));
        if (x <= 100)
            return p.Out();
        const float round = 65.59f - d + 1.3f, low = y - 86.28f + 1.3f; // (its lower corners a little rounded)
        p.Over(kBlack, Fade(kMiddle, 12, 4, y) / 128 * Coverage(Length(std::max(round, 0.0f), std::max(low, 0.0f)) + std::min(std::max(round, low), 0.0f) - 1.3f));
        const float arc = std::max({ 68.11f - Length(x - 67.55f, y - 65.74f), d - 72.6f, 23.72f - y, y - 80 });
        p.Over(kBlack, 0.5f * Coverage(arc));
        const float top = y - 20.75f;
        p.Over(kDialTick, std::max({ Coverage(Outside({ 119 + 0.7f * top, 20.75f, 129.5f + 0.6f * top, 22.5f }, x, y)), Coverage(Outside({ 133.95f, 51, 138.1f, 52.88f }, x, y)),
                              Coverage(Outside({ 133.6f, 81.1f, 142.15f, 83 }, x, y)) }));
        return p.Out();
    });
    for (int y = 0; y < 102 * N; y++)
        for (int x = 0; x < 168 * N; x++)
            t.pixels[size_t(y) * t.w + 336 * N - 1 - x] = t.pixels[size_t(y) * t.w + x];
}

void DialFace(GsTexture& t, const Dial& dial)
{
    const bool speed = dial.middle > 65;
    std::vector<Stroke> digits;
    for (const Number& n : dial.numbers)
    {
        const float wide = speed ? 0.975f : n.text[1] ? 1.1f : 1.14f;
        float x = n.x;
        for (const char* c = n.text; *c; c++)
        {
            const Digit& d = kDialDigits[*c - '0'];
            for (Stroke s : d.strokes)
            {
                for (Point& p : s.p)
                    p.x = x + p.x * wide, p.y += n.y;
                s.clip = { x + s.clip.x0 * wide, n.y + s.clip.y0, x + s.clip.x1 * wide, n.y + s.clip.y1 };
                digits.push_back(std::move(s));
            }
            x += d.next * wide;
        }
    }
    const std::vector<float> ink = Draw(digits, kDialPen, kDialPenX, 130, 100), logo = speed ? Cover(kDialLogo, 130, 100) : std::vector<float>(ink.size(), 0.0f);
    Fill(t, 130, 100, [&](float x, float y) {
        const size_t i = size_t(y * N) * 130 * N + size_t(x * N);
        const float dx = x - dial.middle, dy = y - kDialY, d = Length(dx, dy);
        const auto out = [&](float mark) { return ink[i] > mark ? Texel(kDialInk.r, kDialInk.g, kDialInk.b, 251 * ink[i]) : Texel(kDialTick.r, kDialTick.g, kDialTick.b, 251 * mark); };
        if (d < 51 || d > 61)
            return out(logo[i]);
        // the tick nearest: from, to (texels from the middle) and half as wide as it is
        struct Tick { float from, to, half; };
        constexpr float kTurn = 57.29578f;
        const float step = 220.0f / float(dial.parts);
        float along = std::atan2(dx, -dy) * kTurn - dial.from;
        along = along > 290 ? along - 360 : along < -70 ? along + 360 : along;
        const int k = std::clamp(int(std::lround(along / step)), 0, dial.parts), in = k % dial.each;
        const Tick tick = in * 2 == dial.each ? Tick{ 52.07f, 59.56f, 0.925f }
            : speed                           ? (k == 0 ? Tick{ 54.43f, 59.82f, 0.95f } : Tick{ 55.65f, 59.56f, 0.93f })
            : in == 0                         ? Tick{ 55.58f, 59.56f, 0.915f }
                                              : Tick{ 56.59f, 59.54f, 0.545f };
        const float a = (dial.from + float(k) * step) / kTurn, u = dx * std::sin(a) - dy * std::cos(a), v = std::fabs(dx * std::cos(a) + dy * std::sin(a));
        return out(std::max(logo[i], Coverage(std::max({ tick.from - u, u - tick.to, v - tick.half }))));
    });
}

// the boost's small dial, all in one picture
void BoostDial(GsTexture& t)
{
    static const float kGlass[] = { 86, 85.7f, 84.4f, 81.5f, 74.5f, 62.5f, 45, 27, 13, 5.8f, 2, 0 }; // rows 8, 12...
    static const float kRim[] = { 1, 1, 0.8f, 0.5f, 0.25f, 0.08f, 0 };                              // rows 7, 10...
    static const std::vector<float> turbo = Draw(kTurbo, 0.75f, 0.75f, 54, 54);
    Fill(t, 54, 54, [](float x, float y) {
        const float dx = x - 27, dy = y - 27, d = Length(dx, dy);
        Paint p;
        p.Over(kBlack, Fade(kGlass, 8, 4, y) / 128 * Coverage(d - 25.33f));
        p.Over(kDialRim, Fade(kRim, 7, 3, y) * std::min(Coverage(d - 26.25f), Coverage(25.1f - d)));
        // ticks, 18 degrees apart: longer ones from 0 up, short ones below it
        constexpr float kStep = 0.31415927f;
        const int k = std::clamp(int(std::lround(std::atan2(dx, -dy) / kStep)), -10, 1);
        const float a = (dy > 0 && dx > 0 ? -10 : float(k)) * kStep, u = dx * std::sin(a) - dy * std::cos(a), v = std::fabs(dx * std::cos(a) + dy * std::sin(a));
        const bool low = a < -1.6f;
        p.Over(kDialTick, Coverage(std::max({ (low ? 20.35f : 18.8f) - u, u - 22.25f, v - 0.74f })));
        // the turbo, its mouth fainter
        p.Over(kDialTick, std::max({ turbo[size_t(y * N) * 54 * N + size_t(x * N)], Coverage(Length(x - 41.1f, y - 17.95f) - 2.35f), 0.45f * Coverage(Outside({ 39.4f, 20.75f, 46.2f, 23 }, x, y)) }));
        // 0, + and -
        const float qx = std::max(std::fabs(x - 14.17f) - 1.95f, 0.0f), qy = std::max(std::fabs(y - 27.35f) - 1.6f, 0.0f), inside = std::max(std::fabs(x - 14.17f) - 1.95f, std::fabs(y - 27.35f) - 1.6f);
        const float ring = std::fabs(Length(qx, qy) + std::min(inside, 0.0f) - 0.7f) - 0.57f;
        const float lean = x - 28.05f + (y - 13.55f) / 3;
        p.Over(kDialInk, std::max({ Coverage(ring), Coverage(Outside({ 24, 15.75f, 30, 17 }, x, y)), Coverage(Outside({ -0.62f, 13.55f, 0.62f, 19.25f }, lean, y)), Coverage(Outside({ 24, 39.5f, 30, 41 }, x, y)) }));
        return p.Out();
    });
}

// the distance counter's digits: the race numerals at half their size, side by side
void Odometer(GsTexture& t)
{
    struct Place { char c; float x; };
    static const Place kPlaces[] = { { '9', 1.3f }, { '8', 10.5f }, { '7', 19.56f }, { '6', 28.39f }, { '5', 37.48f }, { '4', 46.52f }, { '3', 55.31f }, { '2', 64.5f }, { '0', 73.56f }, { '1', 81.92f } };
    std::vector<Stroke> strokes;
    for (const Place& at : kPlaces)
        for (const Glyph& g : kNumeralGlyphs)
            if (g.c == at.c)
                for (Stroke s : g.strokes)
                {
                    for (Point& p : s.p)
                        p.x = at.x + 0.51f * p.x, p.y = 1.48f + 0.5f * p.y, p.r *= 0.5f;
                    s.clip = { at.x + 0.51f * s.clip.x0, 1.48f + 0.5f * s.clip.y0, at.x + 0.51f * s.clip.x1, 1.48f + 0.5f * s.clip.y1 };
                    strokes.push_back(std::move(s));
                }
    const std::vector<float> m = Draw(strokes, 1.1f, 1.27f, 128, 12);
    Fill(t, 128, 12, [&](float x, float y) { return Texel(255, 255, 255, 255 * m[size_t(y * N) * 128 * N + size_t(x * N)]); });
}

// the speed's unit by itself: as on the chase view's panel
void SpeedUnit(GsTexture& t, std::vector<Stroke> unit, float dx, float dy)
{
    for (Stroke& s : unit)
    {
        for (Point& p : s.p)
            p.x += dx, p.y += dy;
        s.clip = { s.clip.x0 + dx, s.clip.y0 + dy, s.clip.x1 + dx, s.clip.y1 + dy };
    }
    const std::vector<float> m = Draw(unit, 1.08f, 1.08f, 28, 8);
    Fill(t, 28, 8, [&](float x, float y) { return Texel(kDialTick.r, kDialTick.g, kDialTick.b, 255 * m[size_t(y * N) * 28 * N + size_t(x * N)]); });
}

// the sideways G's strip: from 2 to 2, its ends, middle and halves marked, numbered below
void GStrip(GsTexture& t)
{
    constexpr float kWide = 1.119f, kWideOne = 1.161f, kHigh = 1.062f; // the dials' digits, a little larger
    struct Place { int digit; float x, y; };
    static const Place kPlaces[] = { { 2, 2.17f, 14.9f }, { 1, 54.44f, 14.97f }, { 1, 155.71f, 14.96f }, { 2, 204.6f, 14.9f } };
    std::vector<Stroke> strokes{ { { { 109.84f, 16.97f }, { 109.84f, 15.65f, 1.31f }, { 103.41f, 15.65f, 1.31f }, { 103.41f, 21, 1.31f }, { 109.84f, 21, 1.31f }, { 109.84f, 18.65f }, { 106.02f, 18.65f } }, { 100, 15.05f, 112, 21.55f } } };
    for (const Place& at : kPlaces)
        for (Stroke s : kDialDigits[at.digit].strokes)
        {
            const float wide = at.digit == 1 ? kWideOne : kWide;
            for (Point& p : s.p)
                p.x = at.x + p.x * wide, p.y = at.y + p.y * kHigh;
            s.clip = { at.x + s.clip.x0 * wide, at.y + s.clip.y0 * kHigh, at.x + s.clip.x1 * wide, at.y + s.clip.y1 * kHigh };
            strokes.push_back(std::move(s));
        }
    const std::vector<float> ink = Draw(strokes, 1.21f, 1.26f, 214, 24);
    Fill(t, 214, 24, [&](float x, float y) {
        const float side = std::fabs(x - 107); // (both halves are the same)
        Paint p;
        p.Over(kBlack, 74.0f / 128 * Coverage(Outside({ 0, 3, 102, 12 }, side, y)));
        p.Over(kDialTick, std::max({ Coverage(Outside({ 100.5f, 3, 102, 12 }, side, y)), Coverage(Outside({ -1, 3, 0.5f, 12 }, side, y)), Coverage(Length(side - 50.75f, y - 7.5f) - 1.66f) }));
        p.Over(kDialInk, ink[size_t(y * N) * 214 * N + size_t(x * N)]);
        return p.Out();
    });
}
// what moves along it; the game colours it
void GBall(GsTexture& t)
{
    Fill(t, 7, 7, [](float x, float y) { return Texel(255, 255, 255, 255 * Coverage(Length(x - 3.5f, y - 3.5f) - 2.6f)); });
}

// the cockpit view's throttle or brake: what fills the arc by a dial. The game colours it and cuts it off at the pedal
void PedalArc(GsTexture& t)
{
    Fill(t, 20, 58, [](float x, float y) {
        const float d = Length(x + 53.34f, y - 42.84f);
        return Texel(255, 255, 255, 255 * Coverage(std::max({ 68.55f - d, d - 72.35f, 1 - y, y - 57 })));
    });
}
// the chase view's: the frame round both bars (those are plain boxes of the game's)
void PedalFrame(GsTexture& t)
{
    Fill(t, 22, 66, [](float x, float y) {
        const float side = std::fabs(x - 11);
        Paint p;
        p.Over(kBlack, 0.5f * Coverage(Outside({ 6, 4, 10.25f, 60.25f }, side, y)));
        p.Over(kDialInk, std::max({ Coverage(Outside({ 1.5f, 1, 10.25f, 2.75f }, side, y)), Coverage(Outside({ 1.5f, 31.25f, 4.75f, 33 }, side, y)), Coverage(Outside({ 1.5f, 61.5f, 10.25f, 63.25f }, side, y)) }));
        return p.Out();
    });
}

// ---- the fuel gauges and the warning lamps. Both views' gauges have ten bars: 4.25 texels of each 5.5, a wider gap in the middle
float FuelBar(float along) // how much of it is bar, from the first one's start
{
    if (along > 29.5f)
        along -= 2.75f; // (the second five start at 30.25)
    else if (along > 27)
        return 0;
    const float in = std::fmod(along + 0.6f, 5.5f) - 0.6f; // (a little before a bar is still part of its edge)
    return Coverage(std::max(-in, in - 4.25f));
}
// the cockpit view's, an arc by the speedometer; mirrored, without its lettering, the nitrous' by the rev counter
float FuelArc(float x, float y, float middle, float in, float out)
{
    const float d = Length(x - middle, y - 45.85f);
    return std::max(d - out, in - d);
}
void FuelGauge(GsTexture& t, bool mirrored)
{
    static const std::vector<Stroke> hose{ { { { 5.5f, 26.7f }, { 7.5f, 27.9f, 0.5f }, { 7.5f, 36.5f, 0.6f }, { 9.5f, 36.5f, 0.6f }, { 9.5f, 30.5f, 0.6f }, { 5.5f, 30.5f } }, { 5.5f, 26, 11, 37 } } };
    const std::vector<float> line = Draw(hose, 1, 1, 38, 64);
    Fill(t, 38, 64, [&](float x, float y) {
        const size_t i = size_t(y * N) * 38 * N + size_t(x * N);
        x = mirrored ? 38 - x : x;
        Paint p;
        p.Over(kBlack, 0.5f * Coverage(std::max({ FuelArc(x, y, 89.44f, 68.98f, 72.79f), 4 - y, y - 60 })));
        const float top = y - 0.75f;
        p.Over(kDialTick, std::max({ Coverage(Outside({ 26.5f - 0.5f * top, 0.75f, 37.2f - 0.6f * top, 2.5f }, x, y)), Coverage(Outside({ 13.5f, 31, 21.85f, 32.75f }, x, y)),
                              Coverage(Outside({ 13.87f, 61.25f, 22.37f, 63 }, x, y)) }));
        if (mirrored)
            return p.Out();
        const float f = std::min({ Outside({ 14, 0.75f, 15.5f, 7.25f }, x, y), Outside({ 14, 0.75f, 20.25f, 2.2f }, x, y), Outside({ 14, 3.27f, 20, 4.73f }, x, y) });
        const float e = std::min({ Outside({ 2.5f, 56.75f, 4, 63.25f }, x, y), Outside({ 2.5f, 56.75f, 9, 58.1f }, x, y), Outside({ 2.5f, 59.05f, 8.75f, 60.5f }, x, y), Outside({ 2.5f, 61.85f, 9, 63.25f }, x, y) });
        const float px = std::fabs(x - 3.5f) - 1.9f, py = std::fabs(y - 31.5f) - 4.9f; // the pump, its corners a little round
        const float pump = std::max(Length(std::max(px, 0.0f), std::max(py, 0.0f)) + std::min(std::max(px, py), 0.0f) - 0.6f, -Outside({ 2, 27, 5, 30 }, x, y));
        p.Over(kDialInk, std::max({ Coverage(std::min({ f, e, pump })), line[i] }));
        return p.Out();
    });
}
// what fills it; the game colours it and cuts it off at a bar
void FuelBars(GsTexture& t, bool mirrored)
{
    Fill(t, 38, 64, [=](float x, float y) {
        return Texel(255, 255, 255, 255 * std::min({ FuelBar(y - 3.75f), Coverage(FuelArc(mirrored ? 38 - x : x, y, 89.12f, 68.66f, 72.45f)), Coverage(y - 60) }));
    });
}
// the chase view's, straight
void FuelStrip(GsTexture& t)
{
    Fill(t, 86, 11, [](float x, float y) {
        Paint p;
        p.Over(kBlack, 0.5f * Coverage(Outside({ 15, 5.5f, 71, 9.75f }, x, y)));
        p.Over(kDialTick, Coverage(std::min({ Outside({ 12, 1, 13.74f, 10 }, x, y), Outside({ 42, 1, 43.74f, 10 }, x, y), Outside({ 72.26f, 1, 74, 10 }, x, y) })));
        const float e = std::min({ Outside({ 1.75f, 3.25f, 3.05f, 9.75f }, x, y), Outside({ 1.75f, 3.25f, 8, 4.5f }, x, y), Outside({ 1.75f, 5.8f, 8, 7.2f }, x, y), Outside({ 1.75f, 8.5f, 8, 9.75f }, x, y) });
        const float f = std::min({ Outside({ 78.25f, 3.25f, 79.6f, 9.75f }, x, y), Outside({ 78.25f, 3.25f, 84.25f, 4.5f }, x, y), Outside({ 78.25f, 5.8f, 84.25f, 7.2f }, x, y) });
        p.Over(kDialInk, Coverage(std::min(e, f)));
        return p.Out();
    });
}
void FuelStripBars(GsTexture& t)
{
    Fill(t, 86, 11, [](float x, float y) { return Texel(255, 255, 255, 255 * std::min(FuelBar(x - 14.75f), Coverage(Outside({ 15, 5, 71, 10 }, x, y)))); });
}

// a warning lamp: white lines on a half see-through disc; the game colours them
template <class F> void Lamp(GsTexture& t, const std::vector<float>& lines, F&& more)
{
    Fill(t, 24, 24, [&](float x, float y) {
        Paint p;
        p.Over(kBlack, 0.5f * Coverage(Length(x - 12, y - 12) - 11));
        p.Over({ 255, 255, 255 }, std::max(lines[size_t(y * N) * 24 * N + size_t(x * N)], Coverage(more(x, y))));
        return p.Out();
    });
}
constexpr Box kAnywhere{ 0, 0, 1000, 1000 };
// traction and stability control: an exclamation mark in a triangle
void AidLamp(GsTexture& t)
{
    Lamp(t, Draw({ { { { 12, 16.87f }, { 3.9f, 16.87f }, { 12, 3.04f }, { 20.1f, 16.87f }, { 12, 16.87f } }, kAnywhere } }, 1.76f, 1.76f, 24, 24),
         [](float x, float y) { return std::min(Outside({ 11, 6.7f, 13, 13.53f }, x, y), Outside({ 11, 14.06f, 13, 15.82f }, x, y)); });
}
// anti-lock brakes: one in a circle, between two arcs
void BrakeLamp(GsTexture& t)
{
    Lamp(t, std::vector<float>(24 * 24 * N * N, 0.0f), [](float x, float y) {
        const float side = std::fabs(x - 12), high = std::fabs(y - 12), d = Length(side + 0.08f, high);
        const float ring = std::fabs(Length(side, high) - 5.1f) - 0.865f, arc = std::max({ std::fabs(d - 7.91f) - 0.845f, 0.704f * high - 0.71f * (side + 0.08f), high - 6.3f });
        return std::min({ ring, arc, Outside({ 11, 8.72f, 13, 13.44f }, x, y), Outside({ 11, 14, 13, 15.76f }, x, y) });
    });
}
// the oil's pressure: a can with a handle and a lid, and a drop from its spout
void OilLamp(GsTexture& t)
{
    std::vector<float> lines = Draw({ { { { 8, 15.62f }, { 12.76f, 15.62f }, { 20.2f, 10.05f }, { 13.06f, 11.28f, 1.5f }, { 10.8f, 10.87f, 1.5f }, { 4.61f, 10.87f }, { 4.61f, 15.62f }, { 8, 15.62f } }, kAnywhere },
                                      { { { 5.44f, 8.89f }, { 12, 8.89f } }, kAnywhere },
                                      { { { 8.64f, 8.89f }, { 8.64f, 10.87f } }, kAnywhere } }, 1.34f, 1.34f, 24, 24);
    const std::vector<float> drop = Cover({ { { 20.6f, 11.2f }, { 21.2f, 12.2f, true }, { 21.95f, 13, true }, { 22.05f, 14.35f, true }, { 21, 14.7f, true }, { 19.95f, 14.35f, true }, { 20.1f, 13, true }, { 20.6f, 12.2f, true } } }, 24, 24);
    for (size_t i = 0; i < lines.size(); i++)
        lines[i] = std::max(lines[i], drop[i]);
    Lamp(t, lines, [](float x, float y) { return std::fabs(Length(x - 3.35f, y - 10.15f) - 1.01f) - 0.7f; });
}

// ---- the tyres: the car from above in white lines, its wheels dark. The game draws this into a picture of its own, puts a
// box of each tyre's colour on the wheels and then draws that on the screen. Its right half is its left one mirrored
void TyreCar(GsTexture& t)
{
    static const std::vector<Stroke> car{
        { { { 21, 2.95f }, { 14.5f, 2.95f, 60 }, { 7.2f, 3.95f, 5 }, { 5.6f, 5.6f, 2 }, { 5.2f, 8 } }, kAnywhere }, // the nose
        { { { 21, 65.05f }, { 14.5f, 65.05f, 60 }, { 7.2f, 64.05f, 5 }, { 5.6f, 62.4f, 2 }, { 5.2f, 60 } }, kAnywhere }, // the tail
        { { { 3.9f, 20 }, { 3.9f, 49 } }, kAnywhere }, // the side
        { { { 21, 21.88f }, { 14.5f, 21.88f, 60 }, { 7.35f, 23.05f, 0.7f }, { 12, 32.38f }, { 21, 32.38f } }, kAnywhere }, // the windscreen
        { { { 8.6f, 49 }, { 10.88f, 45, 2 }, { 10.88f, 35, 3 }, { 6.4f, 25.7f, 0.2f }, { 6.4f, 49 } }, kAnywhere }, // the side windows
        { { { 21, 46.62f }, { 12.62f, 46.62f, 0.7f }, { 12.62f, 49.3f } }, kAnywhere }, // the rear window
        { { { 21, 55.35f }, { 11, 55.35f } }, kAnywhere }, // the boot
    };
    const std::vector<float> lines = Draw(car, 1.25f, 1.25f, 40, 68);
    Fill(t, 40, 68, [&](float x, float y) {
        x = std::min(x, 40 - x);
        const float wx = std::fabs(x - 7.38f) - 2.92f, wy = std::fabs(std::fabs(y - 34.5f) - 21) - 5.8f; // the wheels, their corners a little round
        const float wheel = Length(std::max(wx, 0.0f), std::max(wy, 0.0f)) + std::min(std::max(wx, wy), 0.0f) - 1.7f;
        Paint p;
        p.Over({ 255, 255, 255 }, lines[size_t(y * N) * 40 * N + size_t(x * N)]);
        p.Over(kBlack, Coverage(wheel));
        return p.a > 0 ? p.Out() : wheel < 1 ? 0 : 0x00FFFFFFu; // (clear, but in the colour beside it: the game's own picture is smoothed on the screen)
    });
}

// ---- the course map. Every course has its own picture of it (4-bit, all greys: a light line with a soft black shadow),
// so no shape can be listed here: the picture the game draws is traced instead, once, on a thread. Its edges become
// smooth curves that cover each texel as much as the original's line does, give or take the steps its few shades and
// its size left in it; what is too faint or thin for an edge (pit lanes) is put back softly.
constexpr float kGive = 0.22f; // how far from the picture's an edge may be, in texels
struct Grid // values at texel middles, read in between as a cubic B-spline
{
    int w, h;
    std::vector<float> v;
    Grid(int w_, int h_) : w(w_), h(h_), v(size_t(w_) * h_, 0.0f) {}
    float& cell(int x, int y) { return v[size_t(y) * w + x]; }
    float at(int x, int y) const /* past an edge: the edge's */ { return v[size_t(std::clamp(y, 0, h - 1)) * w + std::clamp(x, 0, w - 1)]; }
    // `scale` points to a texel each way, the first half a step in
    std::vector<float> Fine(int scale) const
    {
        const auto weights = [scale](int i, int& first, float* out) {
            const float p = (float(i) + 0.5f) / float(scale) - 0.5f, k = std::floor(p), t = p - k, u = 1 - t;
            first = int(k) - 1;
            out[0] = u * u * u / 6, out[1] = (3 * t * t * t - 6 * t * t + 4) / 6, out[2] = (3 * u * u * u - 6 * u * u + 4) / 6, out[3] = t * t * t / 6;
        };
        const int W = w * scale, H = h * scale;
        std::vector<float> across(size_t(W) * h), out(size_t(W) * H);
        float k[4];
        int f;
        for (int x = 0; x < W; x++)
        {
            weights(x, f, k);
            for (int y = 0; y < h; y++)
                across[size_t(y) * W + x] = k[0] * at(f, y) + k[1] * at(f + 1, y) + k[2] * at(f + 2, y) + k[3] * at(f + 3, y);
        }
        for (int y = 0; y < H; y++)
        {
            weights(y, f, k);
            const float* r[4];
            for (int i = 0; i < 4; i++)
                r[i] = &across[size_t(std::clamp(f + i, 0, h - 1)) * W];
            float* const o = &out[size_t(y) * W];
            for (int x = 0; x < W; x++)
                o[x] = k[0] * r[0][x] + k[1] * r[1][x] + k[2] * r[2][x] + k[3] * r[3][x];
        }
        return out;
    }
};

// finer values averaged back to texels
Grid Coarse(const std::vector<float>& fine, int w, int h, int scale)
{
    Grid out(w, h);
    for (int y = 0; y < h * scale; y++)
        for (int x = 0; x < w * scale; x++)
            out.cell(x / scale, y / scale) += fine[size_t(y) * w * scale + x];
    for (float& v : out.v)
        v /= float(scale * scale);
    return out;
}

// Which way the lines run at each texel, and how surely (0: a corner, a crossing or nothing at all)
struct Flow
{
    Grid x, y, sure;
    explicit Flow(const Grid& g) : x(g.w, g.h), y(g.w, g.h), sure(g.w, g.h)
    {
        Grid t[3] = { x, x, x }; // the slopes' products, then evened out round each texel
        for (int j = 0; j < g.h; j++)
            for (int i = 0; i < g.w; i++)
            {
                const auto v = [&](int dx, int dy) { return g.at(i + dx, j + dy); };
                const float gx = v(1, -1) + 2 * v(1, 0) + v(1, 1) - v(-1, -1) - 2 * v(-1, 0) - v(-1, 1), gy = v(-1, 1) + 2 * v(0, 1) + v(1, 1) - v(-1, -1) - 2 * v(0, -1) - v(1, -1);
                t[0].cell(i, j) = gx * gx, t[1].cell(i, j) = gx * gy, t[2].cell(i, j) = gy * gy;
            }
        for (int j = 0; j < g.h; j++)
            for (int i = 0; i < g.w; i++)
            {
                float m[3] = {};
                for (int dy = -3; dy <= 3; dy++)
                    for (int dx = -3; dx <= 3; dx++)
                        for (int k = 0; k < 3; k++)
                            m[k] += std::as_const(t[k]).at(i + dx, j + dy) * std::exp(-float(dx * dx + dy * dy) / 4.5f);
                const float apart = std::hypot(m[0] - m[2], 2 * m[1]), all = m[0] + m[2], angle = std::atan2(2 * m[1], m[0] - m[2]) / 2;
                if (all < 1e-3f)
                    continue;
                x.cell(i, j) = -std::sin(angle), y.cell(i, j) = std::cos(angle);
                sure.cell(i, j) = std::clamp((apart / all - 0.45f) / 0.35f, 0.0f, 1.0f);
            }
    }
};
// values (`scale` to a texel each way) evened out along the lines they are part of
std::vector<float> AlongLines(const std::vector<float>& v, const Flow& flow, int scale)
{
    const int W = flow.x.w * scale, H = flow.x.h * scale;
    std::vector<float> out = v;
    const auto read = [&](float px, float py) {
        px = std::clamp(px * float(scale) - 0.5f, 0.0f, float(W) - 1.001f), py = std::clamp(py * float(scale) - 0.5f, 0.0f, float(H) - 1.001f);
        const int x = int(px), y = int(py);
        const float fx = px - float(x), fy = py - float(y), *const a = &v[size_t(y) * W + x];
        return (a[0] * (1 - fx) + a[1] * fx) * (1 - fy) + (a[W] * (1 - fx) + a[W + 1] * fx) * fy;
    };
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++)
        {
            const int tx = x / scale, ty = y / scale;
            if (flow.sure.at(tx, ty) <= 0)
                continue;
            float sum = v[size_t(y) * W + x], all = 1;
            for (const float way : { 1.0f, -1.0f })
            {
                constexpr float kStep = 0.5f;
                float px = (float(x) + 0.5f) / float(scale), py = (float(y) + 0.5f) / float(scale), dx = flow.x.at(tx, ty) * way, dy = flow.y.at(tx, ty) * way, weight = 1;
                for (int k = 1; k <= 8; k++)
                {
                    px += dx * kStep, py += dy * kStep;
                    const int cx = int(px), cy = int(py);
                    if (px < 0 || py < 0 || cx >= flow.x.w || cy >= flow.x.h || (weight *= flow.sure.at(cx, cy)) <= 0)
                        break;
                    const float nx = flow.x.at(cx, cy), ny = flow.y.at(cx, cy), same = nx * dx + ny * dy < 0 ? -1.0f : 1.0f;
                    dx = nx * same, dy = ny * same;
                    const float share = weight * std::exp(-float(k * k) / 24);
                    sum += read(px, py) * share, all += share;
                }
            }
            out[size_t(y) * W + x] = sum / all;
        }
    return out;
}

// where the fine field crosses a half: closed lines, what is above it on the same side all along
std::vector<std::vector<Point>> Edges(const std::vector<float>& f, int W, int H, int scale)
{
    // each crossed side between two neighbouring points is a corner of the line, numbered 2 * point + (0: across, 1: down)
    const auto in = [&](int x, int y) { return x >= 0 && y >= 0 && x < W && y < H && f[size_t(y) * W + x] > 0.5f; };
    const auto value = [&](int x, int y) { return x >= 0 && y >= 0 && x < W && y < H ? f[size_t(y) * W + x] : 0.0f; };
    const auto side = [&](int x, int y, int down) { return (int64_t(y + 1) * (W + 2) + x + 1) * 2 + down; };
    std::unordered_map<int64_t, int64_t> next;
    for (int y = -1; y < H; y++)
        for (int x = -1; x < W; x++)
        {
            const bool a = in(x, y), b = in(x + 1, y), c = in(x + 1, y + 1), d = in(x, y + 1);
            if (a == b && b == c && c == d)
                continue;
            const int64_t s[4] = { side(x, y, 0), side(x + 1, y, 1), side(x, y + 1, 0), side(x, y, 1) }; // top, right, bottom, left
            const bool corner[4] = { a, b, c, d };
            // clockwise round the square, the line goes in where it leaves the inside and comes out where it enters it again
            const bool joined = a == c && b == d && (value(x, y) + value(x + 1, y) + value(x, y + 1) + value(x + 1, y + 1)) / 4 > 0.5f;
            for (int i = 0; i < 4; i++)
                if (corner[i] && !corner[(i + 1) & 3])
                    for (int k = 1; k < 4; k++)
                        if (const int j = joined ? (i + k) & 3 : (i + 4 - k) & 3; !corner[j] && corner[(j + 1) & 3])
                        {
                            next[s[i]] = s[j];
                            break;
                        }
        }
    std::vector<std::vector<Point>> out;
    while (!next.empty())
    {
        std::vector<Point> line;
        int64_t corner = next.begin()->first;
        for (auto it = next.begin(); it != next.end(); it = next.find(corner))
        {
            const int64_t n = corner / 2;
            const int x = int(n % (W + 2)) - 1, y = int(n / (W + 2)) - 1, down = int(corner & 1);
            const float v0 = value(x, y), v1 = value(x + !down, y + down), t = std::clamp((0.5f - v0) / (v1 - v0), 0.0f, 1.0f);
            line.push_back({ (float(x) + 0.5f + (down ? 0 : t)) / float(scale), (float(y) + 0.5f + (down ? t : 0)) / float(scale) });
            corner = it->second;
            next.erase(it);
        }
        out.push_back(std::move(line));
    }
    return out;
}

// the line bent as little as it can be with no point more than `give` texels from where it was
Contour Ease(const std::vector<Point>& line, float give)
{
    constexpr float kStep = 0.5f, kPull = 0.25f; // texels between points; how taut the line is (none: it swings out past its corners)
    const size_t m = line.size();
    std::vector<float> along(m + 1, 0.0f);
    for (size_t i = 0; i < m; i++)
        along[i + 1] = along[i] + std::hypot(line[(i + 1) % m].x - line[i].x, line[(i + 1) % m].y - line[i].y);
    const int n = std::max(8, int(along[m] / kStep));
    std::vector<Point> from(n), p, bend(n);
    for (int i = 0, k = 0; i < n; i++)
    {
        const float s = along[m] * float(i) / float(n);
        while (along[k + 1] < s)
            k++;
        const float t = along[k + 1] > along[k] ? (s - along[k]) / (along[k + 1] - along[k]) : 0;
        const Point &a = line[k], &b = line[(size_t(k) + 1) % m];
        from[i] = { a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t };
    }
    p = from;
    const auto wrap = [n](int i) { return i < 0 ? i + n : i >= n ? i - n : i; };
    for (int pass = 0; pass < 1500; pass++)
    {
        for (int i = 0; i < n; i++)
        {
            const Point &a = p[wrap(i - 1)], &b = p[wrap(i + 1)];
            bend[i] = { a.x + b.x - 2 * p[i].x, a.y + b.y - 2 * p[i].y };
        }
        for (int i = 0; i < n; i++)
        {
            const Point &a = bend[wrap(i - 1)], &b = bend[wrap(i + 1)];
            float dx = p[i].x - (a.x + b.x - (2 + kPull) * bend[i].x) * 0.06f - from[i].x, dy = p[i].y - (a.y + b.y - (2 + kPull) * bend[i].y) * 0.06f - from[i].y;
            if (const float d = std::hypot(dx, dy); d > give)
                dx *= give / d, dy *= give / d;
            p[i] = { from[i].x + dx, from[i].y + dy };
        }
    }
    Contour out;
    for (const Point& q : p)
        out.push_back({ q.x, q.y, true });
    return out;
}

// how much of each finer texel the shapes cover whose shares of the texels are given
std::vector<float> Trace(const Grid& share)
{
    constexpr int kScale = 4;
    const int w = share.w, h = share.h;
    // a smooth field whose crossings of a half give those shares
    Grid field = share;
    std::vector<float> f;
    for (int pass = 0;; pass++)
    {
        f = field.Fine(kScale);
        if (pass == 5)
            break;
        std::vector<float> in(f.size(), 0.0f);
        for (int y = 1; y + 1 < h * kScale; y++)
            for (int x = 1; x + 1 < w * kScale; x++)
            {
                const float* const v = &f[size_t(y) * w * kScale + x];
                if (*v > 0.02f)
                    in[size_t(y) * w * kScale + x] = std::clamp((*v - 0.5f) / (std::hypot(v[1] - v[-1], v[w * kScale] - v[-w * kScale]) / 2 + 1e-4f) + 0.5f, 0.0f, 1.0f);
            }
        const Grid got = Coarse(in, w, h, kScale);
        for (size_t i = 0; i < field.v.size(); i++)
            field.v[i] += share.v[i] - got.v[i];
        const Grid was = field;
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++)
                if (share.at(x, y) > 0 && share.at(x, y) < 1)
                {
                    float sum = 0;
                    for (int k = 0; k < 9; k++)
                        sum += was.at(x - 1 + k % 3, y - 1 + k / 3);
                    field.cell(x, y) += 0.12f * (sum / 9 - was.at(x, y));
                }
    }
    const Flow flow(share);
    f = AlongLines(f, flow, kScale);
    std::vector<Contour> shapes;
    for (const std::vector<Point>& line : Edges(f, w * kScale, h * kScale, kScale))
        if (line.size() > 8)
            shapes.push_back(Ease(line, kGive));
    std::vector<float> out = Cover(shapes, w, h);
    // what that leaves out
    const Grid got = Coarse(out, w, h, N);
    Grid left(w, h), faint(w, h);
    for (size_t i = 0; i < left.v.size(); i++)
        left.v[i] = share.v[i] - got.v[i];
    left.v = AlongLines(left.v, flow, 1);
    bool any = false;
    for (size_t i = 0; i < left.v.size(); i++)
        if (const float d = left.v[i], t = std::clamp((std::fabs(d) - (d > 0 ? 0.08f : 0.15f)) / 0.12f, 0.0f, 1.0f); t > 0)
            faint.v[i] = d * t * t * (3 - 2 * t), any = true;
    if (any)
    {
        const std::vector<float> soft = faint.Fine(N);
        for (size_t i = 0; i < out.size(); i++)
            out[i] = std::clamp(out[i] + soft[i], 0.0f, 1.0f);
    }
    return out;
}

// whether the w x h part of the picture is a course map: greys only, clear round it, a half see-through light line and
// its shadow, in the 16 shades of a 4-bit picture
bool IsMap(const std::vector<uint32_t>& px, int tw, int w, int h)
{
    std::vector<uint32_t> shades;
    uint32_t light = 0, clear = 0;
    bool shadow = false;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++)
        {
            const uint32_t p = px[size_t(y) * tw + x], a = p >> 24;
            clear += a == 0;
            if (std::find(shades.begin(), shades.end(), p) != shades.end())
                continue;
            const int r = int(p & 0xFF), g = int((p >> 8) & 0xFF), b = int((p >> 16) & 0xFF);
            if (shades.size() >= 16 || std::abs(r - g) > 3 || std::abs(g - b) > 3 || a > 0x84)
                return false;
            if (r < 13 && a >= 0x60) // (the shadow is always well short of the line's alpha)
                return false;
            shades.push_back(p);
            if (r > 240)
                light = std::max(light, a);
            shadow = shadow || (r < 13 && a > 0x30);
        }
    return light > 0x78 && shadow && clear > uint32_t(w * h) / 4;
}

void CourseMap(const std::vector<uint32_t>& px, int tw, int w, int h, GsTexture& out)
{
    const auto shade = [&](int x, int y) { return px[size_t(y) * tw + x]; };
    float top = 0, dark = 0; // the line's alpha, its shadow's at its darkest
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++)
        {
            const uint32_t p = shade(x, y);
            top = std::max(top, float(p >> 24));
            if ((p & 0xFF) < 13)
                dark = std::max(dark, float(p >> 24));
        }
    // how much light line is in each shade: the light it gives and its alpha each tell, a little apart
    const auto line = [&](uint32_t p) {
        const float a = float(p >> 24);
        return a < dark - 1 ? 0.0f : (std::clamp((a - dark) / (top - dark), 0.0f, 1.0f) + 2 * float(p & 0xFF) * a / (255 * top)) / 3;
    };
    Grid share(w, h), shadow(w, h);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++)
            share.cell(x, y) = line(shade(x, y)), shadow.cell(x, y) = std::min(float(shade(x, y) >> 24), dark);
    // areas of one grey in between (the practice courses' ground) are shapes of their own under the lighter ones
    std::unordered_map<uint32_t, int> flat;
    for (int y = 1; y + 1 < h; y++)
        for (int x = 1; x + 1 < w; x++)
        {
            const uint32_t p = shade(x, y);
            bool same = share.at(x, y) > 0.1f && share.at(x, y) < 0.95f;
            for (int k = 0; same && k < 9; k++)
                same = shade(x - 1 + k % 3, y - 1 + k / 3) == p;
            flat[p] += same;
        }
    std::vector<std::pair<float, uint32_t>> levels;
    for (const auto& [p, count] : flat)
        if (count > 60)
            levels.push_back({ line(p), p });
    std::sort(levels.begin(), levels.end());
    levels.push_back({ 1.0f, 0 });
    std::vector<float> fine(size_t(w) * h * N * N, 0.0f);
    float below = 0;
    for (const auto& [level, p] : levels)
    {
        if (level - below < 0.04f && level < 1)
            continue;
        Grid part(w, h);
        for (size_t i = 0; i < part.v.size(); i++)
            part.v[i] = std::clamp((share.v[i] - below) / (level - below), 0.0f, 1.0f);
        const std::vector<float> in = Trace(part);
        for (size_t i = 0; i < fine.size(); i++)
            fine[i] += in[i] * (level - below);
        below = level;
    }
    // a flat area keeps its very grey and alpha; in between, as much of each as there is line
    std::vector<std::array<float, 3>> tones{ { 0, 0, dark } };
    for (const auto& [level, p] : levels)
        if (p)
            tones.push_back({ level, float(p & 0xFF), float(p >> 24) });
    tones.push_back({ 1, 255, top });
    const std::vector<float> black = shadow.Fine(N);
    for (int y = 0; y < h * N; y++)
        for (int x = 0; x < w * N; x++)
        {
            const size_t i = size_t(y) * w * N + x;
            const float v = std::clamp(fine[i], 0.0f, 1.0f);
            size_t k = 1;
            while (k + 1 < tones.size() && v > tones[k][0])
                k++;
            const auto &a = tones[k - 1], &b = tones[k];
            const float t = (v - a[0]) / (b[0] - a[0]), grey = a[1] + (b[1] - a[1]) * t;
            out.pixels[size_t(y) * out.w + x] = Texel(grey, grey, grey, a[2] + (b[2] - a[2]) * t - (dark - black[i]) * (1 - v));
        }
}

// the pictures: the texture's size, the part of it the game draws from (CLAMP's region, from 0, 0) and that part's hash;
// room: how many texels more round each sprite to draw, where the new shape needs it (the originals leave that empty);
// some: only kSigns of it are drawn; later: a big one, drawn when the game first draws it (Later) and not with the others
const struct Known { uint32_t tw, th; int w, h; uint64_t hash; const char* name; void (*draw)(GsTexture&);
    float room = 0; bool some = false, later = false; } kKnown[] = {
    { 128, 64, 128, 39, 0x823E2C8721357B82ull, "numerals", Numerals },
    { 128, 32, 82, 26, 0xDAEA05C8840D2115ull, "speed panel, mph", [](GsTexture& t) { SpeedPanel(t, kMph, 1.09f); } },
    { 128, 32, 82, 26, 0x94EFDF02245966FDull, "speed panel, km/h", [](GsTexture& t) { SpeedPanel(t, kKmh, 1.05f); } },
    { 256, 16, 160, 10, 0x65C4CA834B2EE8AFull, "rev bar", RevBar },
    { 32, 32, 24, 26, 0x2A440934CD0D153Full, "gear box", GearBox },
    { 8, 8, 8, 8, 0x9C6F9070F070CADDull, "shift lamp", ShiftLamp },
    { 128, 128, 128, 95, 0x5B3DD99FE8DE3036ull, "italic numerals", Italics, 0.5f },
    { 128, 32, 74, 20, 0xED38B490F7DE2DFEull, "position label", [](GsTexture& t) { Label(t, kPosition, 74, 20, 2, 1.75f); } },
    { 64, 32, 42, 20, 0x10CA2630ACB972A1ull, "lap label", [](GsTexture& t) { Label(t, kLap, 42, 20, 1.75f, 1.75f); } },
    { 64, 64, 42, 42, 0xCEBA0C49BF589DBFull, "position box", PositionBox },
    { 32, 32, 24, 24, 0x4D1E0B5D8B58A45Dull, "stopwatch", Stopwatch },
    { 128, 32, 80, 20, 0xD3E707DDEC2EC143ull, "best lap label", [](GsTexture& t) { Label(t, Letters(kBest, { { kPosition, 6, 1, 0.09f, 0 }, { kPosition, 11, 1, -4.24f, 0 }, { kLap, 0, 1, 40.12f, 0.5f }, { kLap, 1, 2, 40.08f, 0.5f }, { kLap, 3, 2, 40.16f, 0.5f } }), 80, 20, 2, 1.75f); } },
    { 128, 32, 80, 20, 0xABB83ADF88B5586Aull, "last lap label", [](GsTexture& t) { Label(t, Letters({}, { { kLap, 0, 1, -1.53f, 0.5f }, { kLap, 1, 2, -1.56f, 0.5f }, { kPosition, 6, 1, -1.06f, 0 }, { kPosition, 11, 1, -5.36f, 0 }, { kLap, 0, 1, 39, 0.5f }, { kLap, 1, 2, 38.94f, 0.5f }, { kLap, 3, 2, 38.98f, 0.5f } }), 80, 20, 2, 1.75f); } },
    { 128, 512, 128, 487, 0x72D0F30CC0A0E710ull, "small lettering", SmallLettering, 0.5f, true },
    { 32, 32, 22, 22, 0x9133BE8B6AF0A513ull, "course map, own car", OwnDot },
    { 16, 16, 10, 10, 0xB4FFB3F470966AD3ull, "course map, other cars", RivalDot },
    { 512, 128, 336, 102, 0x0CE59CB5308F4E70ull, "dials' panel", DialPanel, 0, false, true },
    { 256, 128, 130, 100, 0xDA7B55AA77FB26A1ull, "dial to 4000 rpm", [](GsTexture& t) { DialFace(t, kDials[0]); }, 0, false, true },
    { 256, 128, 130, 100, 0xB442DF3FCA4709A1ull, "dial to 5000 rpm", [](GsTexture& t) { DialFace(t, kDials[1]); }, 0, false, true },
    { 256, 128, 130, 100, 0x587311997F5B5721ull, "dial to 6000 rpm", [](GsTexture& t) { DialFace(t, kDials[2]); }, 0, false, true },
    { 256, 128, 130, 100, 0xCFEE2B1961E664B1ull, "dial to 7000 rpm", [](GsTexture& t) { DialFace(t, kDials[3]); }, 0, false, true },
    { 256, 128, 130, 100, 0xE858527A8D50D531ull, "dial to 8000 rpm", [](GsTexture& t) { DialFace(t, kDials[4]); }, 0, false, true },
    { 256, 128, 130, 100, 0x8BE58E627A425907ull, "dial to 9000 rpm", [](GsTexture& t) { DialFace(t, kDials[5]); }, 0, false, true },
    { 256, 128, 130, 100, 0x5076B72D8A3383D7ull, "dial to 10000 rpm", [](GsTexture& t) { DialFace(t, kDials[6]); }, 0, false, true },
    { 256, 128, 130, 100, 0xD50615C8EDDD3DD7ull, "dial to 12000 rpm", [](GsTexture& t) { DialFace(t, kDials[7]); }, 0, false, true },
    { 256, 128, 130, 100, 0x59A946D396C29167ull, "dial to 18000 rpm", [](GsTexture& t) { DialFace(t, kDials[8]); }, 0, false, true },
    { 256, 128, 130, 100, 0x9D69945FB9F4B1E7ull, "dial to 160", [](GsTexture& t) { DialFace(t, kDials[9]); }, 0, false, true },
    { 256, 128, 130, 100, 0x23195DAFB60F81E7ull, "dial to 80", [](GsTexture& t) { DialFace(t, kDials[10]); }, 0, false, true },
    { 256, 128, 130, 100, 0x8E7C3E86C6E00967ull, "dial to 240", [](GsTexture& t) { DialFace(t, kDials[11]); }, 0, false, true },
    { 256, 128, 130, 100, 0xF9E49A479E9F62E7ull, "dial to 320", [](GsTexture& t) { DialFace(t, kDials[12]); }, 0, false, true },
    { 64, 64, 54, 54, 0xE156FC3455CA3CFCull, "boost dial", BoostDial },
    { 128, 16, 128, 12, 0x6F3EA8219A0A3529ull, "odometer", Odometer },
    { 32, 8, 28, 8, 0x1DC2F42FC0D1B67Dull, "speed's unit, mph", [](GsTexture& t) { SpeedUnit(t, kMph, -51.31f, -4.55f); } },
    { 32, 8, 28, 8, 0x663450152AB812ADull, "speed's unit, km/h", [](GsTexture& t) { SpeedUnit(t, kKmh, -51.57f, -4.57f); } },
    { 256, 32, 214, 24, 0xBC291A3A0616995Full, "G strip", GStrip },
    { 8, 8, 7, 7, 0xEDB8482604095897ull, "G ball", GBall },
    { 32, 64, 20, 58, 0xD55B5DE0668EF8F7ull, "pedal arc", PedalArc },
    { 32, 128, 22, 66, 0x555780C601AFE4B7ull, "pedal frame", PedalFrame },
    { 64, 64, 38, 64, 0x32715B4DC84DFDA5ull, "fuel gauge, cockpit", [](GsTexture& t) { FuelGauge(t, false); } },
    { 64, 64, 38, 64, 0x74FD0CB90100A7E5ull, "fuel bars, cockpit", [](GsTexture& t) { FuelBars(t, false); } },
    { 64, 64, 38, 64, 0x5A72651996839D0Eull, "nitrous gauge", [](GsTexture& t) { FuelGauge(t, true); } },
    { 64, 64, 38, 64, 0x1792A66C1100A7E5ull, "nitrous bars", [](GsTexture& t) { FuelBars(t, true); } },
    { 128, 16, 86, 11, 0x3F72723DA9796640ull, "fuel gauge, chase view", FuelStrip },
    { 128, 16, 86, 11, 0x918384C1A75DF124ull, "fuel bars, chase view", FuelStripBars },
    { 32, 32, 24, 24, 0xA8C50E1D16DA173Dull, "driving aids' lamp", AidLamp },
    { 32, 32, 24, 24, 0xFF12172CFAA2D08Dull, "brakes' lamp", BrakeLamp },
    { 32, 32, 24, 24, 0x7214E24FC7BED4E2ull, "oil lamp", OilLamp },
    { 64, 128, 40, 68, 0x00405CC3B158FCD5ull, "tyres", TyreCar },
    // (last: it takes a third of the time, and the others need not wait for it)
    { 128, 1024, 128, 695, 0x2D1C75EEDDD8D28Cull, "banner lettering", BannerLettering, 0.5f },
};

GsTexture g_made[std::size(kKnown)];
std::atomic<size_t> g_ready{ 0 }; // how many of them are drawn

// all but the later ones, once, on a thread of their own (40 ms at a race's first picture otherwise)
void DrawAll()
{
    const auto t0 = std::chrono::steady_clock::now();
    for (size_t i = 0; i < std::size(kKnown); i++)
    {
        if (kKnown[i].later)
            continue;
        GsTexture& t = g_made[i];
        t.w = kKnown[i].tw * N, t.h = (kKnown[i].th > 512 ? kKnown[i].h : kKnown[i].th) * N; // (a tall one without the rows past its part: 10 MB)
        t.pixels.assign(size_t(t.w) * t.h, 0);
        kKnown[i].draw(t);
        HashTexture(t);
        if (i + 2 >= std::size(kKnown)) // (all but the last appear together)
            g_ready.store(i + 1, std::memory_order_release);
    }
    Log("hud art: %zu pictures drawn in %.0f ms", std::size(kKnown), std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
}

uint64_t HashPart(const GsTexture& tx, int w, int h)
{
    uint64_t v = 0xCBF29CE484222325ull ^ uint64_t(w << 16 | h);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++)
            v = (v ^ tx.pixels[size_t(y) * tx.w + x]) * 0x100000001B3ull;
    return v;
}

// The pictures drawn when first needed: the course maps traced and the dials, the newest first. The last ones used are
// kept, within a budget that a race's own (some 50 MB) fit in. Found and dropped on the renderer's thread, filled on one
// of their own
struct LaterOne { uint64_t hash; GsTexture picture; std::atomic<bool> ready{ false }; };
std::list<LaterOne>& g_later = *new std::list<LaterOne>; // (never freed: a thread may still be at one as the game ends)

// (get(): the function that draws it, with a copy of whatever that needs)
template <class Get> const GsTexture* Later(uint64_t hash, uint32_t tw, uint32_t th, const char* name, Get&& get)
{
    constexpr size_t kTexels = 64 << 18; // 64 MB of them
    for (auto it = g_later.begin(); it != g_later.end(); ++it)
        if (it->hash == hash)
        {
            g_later.splice(g_later.begin(), g_later, it);
            return it->ready.load(std::memory_order_acquire) ? &it->picture : nullptr;
        }
    size_t held = size_t(tw) * N * th * N;
    for (auto it = g_later.begin(); it != g_later.end();)
    {
        const bool ready = it->ready.load(std::memory_order_acquire);
        held += ready ? it->picture.pixels.size() : 0;
        it = ready && held > kTexels ? g_later.erase(it) : std::next(it);
    }
    LaterOne& one = g_later.emplace_front();
    one.hash = hash;
    std::thread([&one, tw, th, name, draw = get()] {
        try
        {
            const auto t0 = std::chrono::steady_clock::now();
            GsTexture& t = one.picture;
            t.w = tw * N, t.h = th * N;
            t.pixels.assign(size_t(t.w) * t.h, 0);
            draw(t);
            HashTexture(t);
            Log("hud art: %s drawn in %.0f ms", name, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
            one.ready.store(true, std::memory_order_release);
        }
        catch (const std::bad_alloc&) // (a map takes some 60 MB while at it, 16 to keep)
        {
            one.picture = {};
            Log("hud art: no memory to draw the %s; the game's own stays", name);
        }
    }).detach();
    return nullptr;
}
}

const GsTexture* hal::HudArt(const GsTexture& tx, uint64_t clamp, float& room, bool& some)
{
    static const bool started = [] { std::thread(DrawAll).detach(); return true; }();
    if (!started || !g_ready.load(std::memory_order_acquire))
        return nullptr;
    const int w = int((clamp >> 14) & 0x3FF) + 1, h = int((clamp >> 34) & 0x3FF) + 1;
    if ((clamp & 15) != 10 || (clamp & 0x3FF0) || ((clamp >> 24) & 0x3FF)) // (a region from 0, 0)
        return nullptr;
    bool size = false;
    for (const Known& k : kKnown)
        size = size || (k.w == w && k.h == h && k.tw == tx.w && k.th == tx.h);
    const bool map = tx.w == 256 && tx.h == 256 && w >= 120 && w <= 248 && h >= 120 && h <= 248; // (180 x 180, or near it)
    if (!size && !map)
        return nullptr;
    // (by the whole texture's hash: what lies past the part drawn is whatever local memory held)
    static bool told[std::size(kKnown)];
    constexpr int kMap = -2;
    struct Seen { int what; uint64_t hash; };         // what: an index in kKnown, -1 for none, or kMap
    static std::unordered_map<uint64_t, Seen> seen;
    if (seen.size() > 4096)
        seen.clear();
    const auto [it, first] = seen.try_emplace(tx.hash ^ clamp * 0x9E3779B97F4A7C15ull, Seen{ -1, 0 });
    int& what = it->second.what;
    if (first)
    {
        const uint64_t hash = it->second.hash = HashPart(tx, w, h);
        for (int i = 0; i < int(std::size(kKnown)); i++)
            if (kKnown[i].w == w && kKnown[i].h == h && kKnown[i].hash == hash)
                what = i;
        if (map && what < 0 && IsMap(tx.pixels, int(tx.w), w, h))
            what = kMap;
    }
    if (what == kMap)
        return Later(it->second.hash, tx.w, tx.h, "course map", [&] { return [px = tx.pixels, tw = int(tx.w), w, h](GsTexture& t) { CourseMap(px, tw, w, h, t); }; });
    if (what < 0)
        return nullptr;
    const Known& known = kKnown[what];
    if (first && !told[what])
        told[what] = true, Log("hud art: %s found", known.name);
    if (size_t(what) >= g_ready.load(std::memory_order_acquire))
        return nullptr;
    room = known.room, some = known.some;
    return known.later ? Later(known.hash, known.tw, known.th, known.name, [&] { return known.draw; }) : &g_made[what];
}

bool hal::HudArtHas(float u0, float v0, float u1, float v1)
{
    for (const Sign& g : kSigns)
        if (std::min(u0, u1) > float(g.x) - 0.6f && std::min(v0, v1) > float(g.y) - 0.6f && std::max(u0, u1) < float(g.x + g.w) + 0.6f && std::max(v0, v1) < float(g.y + g.h) + 0.6f)
            return true;
    return false;
}
