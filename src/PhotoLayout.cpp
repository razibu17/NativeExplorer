#include "PhotoLayout.h"

#include <cmath>

void PhotoLayout::Build(const std::vector<float>& ratios, int width, int rowHeight, int gap) {
    constexpr float kTallest = 1.35f;  // a row can be this much taller than asked, to fill the width
    const int n = static_cast<int>(ratios.size());
    rows_.clear();
    cells_.assign(ratios.size(), Span{});
    const int avail = std::max(1, width - 2 * gap);
    const float wanted = static_cast<float>(std::max(16, rowHeight));
    auto ratio = [&](int i) {
        const float r = ratios[static_cast<size_t>(i)];
        return r > 0 && std::isfinite(r) ? std::clamp(r, kMinRatio, kMaxRatio) : 1.0f;
    };
    int y = gap;
    for (int first = 0; first < n;) {
        float sum = 0;
        int end = first;
        float h = wanted;
        bool fill = false;
        while (end < n) {
            const float with = static_cast<float>(avail - gap * (end - first)) / (sum + ratio(end));
            if (with > wanted) {
                sum += ratio(end++);
                continue;
            }
            // The row is full with this item. Without it, the row is taller: the nearest to the height asked wins.
            fill = true;
            const float without = end > first ? static_cast<float>(avail - gap * (end - first - 1)) / sum : 0.0f;
            if (end > first && without <= wanted * kTallest && without - wanted < wanted - with) {
                h = without;
            } else {
                h = with;
                ++end;
            }
            break;
        }
        h = std::max(1.0f, h);
        const int rowH = static_cast<int>(std::lround(h));
        rows_.push_back({first, end - first, y, rowH});
        float x = static_cast<float>(gap);
        int free = gap;  // first free pixel: items never overlap, even one pixel wide
        for (int i = first; i < end; ++i) {
            const int left = std::max(free, static_cast<int>(std::lround(x)));
            x += ratio(i) * h;
            // The last one absorbs the rounding.
            const int right = fill && i == end - 1 ? gap + avail : static_cast<int>(std::lround(x));
            cells_[static_cast<size_t>(i)] = {left, std::max(1, right - left)};
            x += static_cast<float>(gap);
            free = cells_[static_cast<size_t>(i)].x + cells_[static_cast<size_t>(i)].w + gap;
        }
        y += rowH + gap;
        first = end;
    }
    height_ = n > 0 ? y : 0;
}

int PhotoLayout::RowOf(int index) const {
    const auto it = std::upper_bound(rows_.begin(), rows_.end(), index, [](int i, const Row& r) { return i < r.first; });
    return static_cast<int>(it - rows_.begin()) - 1;
}

int PhotoLayout::RowAt(int y) const {
    const auto it = std::lower_bound(rows_.begin(), rows_.end(), y, [](const Row& r, int v) { return r.y + r.h <= v; });
    return static_cast<int>(it - rows_.begin());
}

RECT PhotoLayout::Cell(int index) const {
    if (index < 0 || index >= Count()) {
        return RECT{};
    }
    const Row& r = rows_[static_cast<size_t>(RowOf(index))];
    const Span& s = cells_[static_cast<size_t>(index)];
    return RECT{s.x, r.y, s.x + s.w, r.y + r.h};
}

int PhotoLayout::Hit(int x, int y) const {
    const size_t row = static_cast<size_t>(RowAt(y));
    if (row >= rows_.size() || y < rows_[row].y) {
        return -1;
    }
    for (int i = rows_[row].first; i < rows_[row].first + rows_[row].count; ++i) {
        const Span& s = cells_[static_cast<size_t>(i)];
        if (x >= s.x && x < s.x + s.w) {
            return i;
        }
    }
    return -1;
}

std::vector<int> PhotoLayout::Inside(const RECT& band) const {
    std::vector<int> found;
    for (size_t row = static_cast<size_t>(RowAt(band.top)); row < rows_.size() && rows_[row].y < band.bottom; ++row) {
        for (int i = rows_[row].first; i < rows_[row].first + rows_[row].count; ++i) {
            const Span& s = cells_[static_cast<size_t>(i)];
            if (s.x < band.right && s.x + s.w > band.left) {
                found.push_back(i);
            }
        }
    }
    return found;
}

std::pair<int, int> PhotoLayout::Visible(int top, int bottom) const {
    const size_t first = static_cast<size_t>(RowAt(top));
    if (first >= rows_.size()) {
        return {Count(), Count()};
    }
    size_t last = first;
    while (last < rows_.size() && rows_[last].y < bottom) {
        ++last;
    }
    const int end = last == first ? rows_[first].first : rows_[last - 1].first + rows_[last - 1].count;
    return {rows_[first].first, end};
}

int PhotoLayout::Nearest(int row, int center) const {
    const Row& r = rows_[static_cast<size_t>(row)];
    int best = r.first;
    int distance = INT_MAX;
    for (int i = r.first; i < r.first + r.count; ++i) {
        const Span& s = cells_[static_cast<size_t>(i)];
        const int d = std::abs(s.x + s.w / 2 - center);
        if (d < distance) {
            distance = d;
            best = i;
        }
    }
    return best;
}

int PhotoLayout::Above(int index) const {
    if (index < 0 || index >= Count()) {
        return index;
    }
    const RECT c = Cell(index);
    const int row = RowOf(index);
    return row > 0 ? Nearest(row - 1, (c.left + c.right) / 2) : index;
}

int PhotoLayout::Below(int index) const {
    if (index < 0 || index >= Count()) {
        return index;
    }
    const RECT c = Cell(index);
    const int row = RowOf(index);
    return row + 1 < static_cast<int>(rows_.size()) ? Nearest(row + 1, (c.left + c.right) / 2) : index;
}

int PhotoLayout::AtDistance(int index, int dy) const {
    if (index < 0 || index >= Count()) {
        return index;
    }
    const RECT c = Cell(index);
    const int last = static_cast<int>(rows_.size()) - 1;
    const int from = RowOf(index);
    int row = std::clamp(RowAt(c.top + dy), 0, last);
    if (row == from) {  // rows taller than the window
        row = std::clamp(from + (dy > 0 ? 1 : -1), 0, last);
    }
    return row == from ? index : Nearest(row, (c.left + c.right) / 2);
}
