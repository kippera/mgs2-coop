// Made by tools/padpic.py: the controller of the CONTROLS page. Runs of two bytes: alpha (4 bits), length - 1 (12 bits)
#pragma once
constexpr int kPadW = 1024, kPadH = 672;   // the drawing; below it, at the same places, the buttons filled in, then the signs on them
enum : unsigned { PB_TRIANGLE = 1u << 0, PB_CIRCLE = 1u << 1, PB_CROSS = 1u << 2, PB_SQUARE = 1u << 3, PB_UP = 1u << 4, PB_RIGHT = 1u << 5, PB_DOWN = 1u << 6, PB_LEFT = 1u << 7, PB_L2 = 1u << 8, PB_L1 = 1u << 9, PB_R2 = 1u << 10, PB_R1 = 1u << 11, PB_SELECT = 1u << 12, PB_START = 1u << 13, PB_L3 = 1u << 14, PB_R3 = 1u << 15 };
constexpr short kPadBox[][4] = {{766, 146, 851, 231}, {840, 220, 925, 305}, {766, 293, 851, 378}, {693, 220, 777, 305}, {182, 173, 247, 249}, {228, 230, 303, 295}, {182, 276, 247, 351}, {126, 230, 201, 295}, {156, 0, 273, 60}, {124, 39, 304, 134}, {750, 0, 867, 60}, {719, 39, 899, 134}, {392, 242, 449, 281}, {574, 243, 631, 281}, {289, 334, 436, 481}, {586, 334, 734, 481}};
constexpr unsigned kPadLow = PB_L2 | PB_R2; constexpr int kPadLowBy = 504;   // these filled ones lie lower still
