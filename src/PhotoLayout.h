#pragma once

#include "Common.h"

// Placement of the Photos view: items of the same height side by side, each with its own shape (width / height),
// in rows that fill the width. Pure computation, in pixels from the top of the content.
class PhotoLayout {
public:
    // Extreme shapes are shown whole inside a cell limited to these.
    static constexpr float kMinRatio = 0.25f;
    static constexpr float kMaxRatio = 6.0f;

    void Build(const std::vector<float>& ratios, int width, int rowHeight, int gap);

    int Count() const { return static_cast<int>(cells_.size()); }
    int Height() const { return height_; }
    RECT Cell(int index) const;  // empty for an invalid index
    int Hit(int x, int y) const;  // -1 between the items
    std::vector<int> Inside(const RECT& band) const;
    // First and last + 1 item of the rows between two heights.
    std::pair<int, int> Visible(int top, int bottom) const;
    int Above(int index) const;  // nearest item of the previous row, or index
    int Below(int index) const;
    int AtDistance(int index, int dy) const;  // nearest item about dy lower (or higher)

private:
    struct Row {
        int first;
        int count;
        int y;
        int h;
    };
    struct Span {
        int x;
        int w;
    };
    int RowOf(int index) const;
    int RowAt(int y) const;  // row containing y, or the next one
    int Nearest(int row, int center) const;

    std::vector<Row> rows_;
    std::vector<Span> cells_;
    int height_ = 0;
};
