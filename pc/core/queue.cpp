#include "queue.hpp"

#include <algorithm>

namespace mx {

void Queue::set(std::vector<std::string> list, const std::string& current) {
    ids = std::move(list);
    randomChain = false;
    auto it = std::find(ids.begin(), ids.end(), current);
    index = it == ids.end() ? -1 : static_cast<int>(it - ids.begin());
}

const std::string* Queue::current() const {
    if (index < 0 || index >= static_cast<int>(ids.size())) return nullptr;
    return &ids[static_cast<std::size_t>(index)];
}

int nextPlayable(const Queue& q, int dir, const std::function<bool(const std::string&)>& playable) {
    int n = static_cast<int>(q.ids.size());
    for (int k = 1; k <= n; ++k) {
        int i = ((q.index + dir * k) % n + n) % n;
        if (playable(q.ids[static_cast<std::size_t>(i)])) return i;
    }
    return -1;
}

StepResult step(Queue& q, int dir, bool automatic, const std::function<bool(const std::string&)>& playable,
                const std::function<int(int)>& rnd) {
    int n = static_cast<int>(q.ids.size());
    if (n == 0) return {q.randomChain && dir > 0 ? StepResult::NeedRandom : StepResult::Nothing, -1};
    if (q.randomChain && dir > 0 && n == 1) return {StepResult::NeedRandom, -1};

    int i = (q.shuffle && dir > 0) ? rnd(n) : q.index + dir;
    if (i >= n) {
        if (q.loop == Loop::All || !automatic) i = 0;
        else return {StepResult::Stop, -1};
    }
    if (i < 0) i = n - 1;
    if (!playable(q.ids[static_cast<std::size_t>(i)])) {
        Queue probe = q;
        probe.index = i;
        // ищем дальше от выбранной позиции; сам i уже не годится
        int j = nextPlayable(probe, dir == 0 ? 1 : dir, playable);
        if (j < 0) return {StepResult::NoPlayable, -1};
        i = j;
    }
    q.index = i;
    return {StepResult::Play, i};
}

namespace {
void takeOut(Queue& q, const std::string& id) {
    for (int i = static_cast<int>(q.ids.size()) - 1; i >= 0; --i)
        if (i != q.index && q.ids[static_cast<std::size_t>(i)] == id) removeAt(q, i);
}
bool isCurrent(const Queue& q, const std::string& id) { return q.current() && *q.current() == id; }
}  // namespace

void removeAt(Queue& q, int i) {
    if (i < 0 || i >= static_cast<int>(q.ids.size()) || i == q.index) return;
    q.ids.erase(q.ids.begin() + i);
    if (i < q.index) --q.index;
}

void insertNext(Queue& q, const std::string& id) {
    if (isCurrent(q, id)) return;
    takeOut(q, id);
    q.ids.insert(q.ids.begin() + (q.index + 1), id);
    q.randomChain = false;
}

void appendQueue(Queue& q, const std::string& id) {
    if (isCurrent(q, id)) return;
    takeOut(q, id);
    q.ids.push_back(id);
    q.randomChain = false;
}

void moveUpcoming(Queue& q, int i, int delta) {
    const int j = i + delta, n = static_cast<int>(q.ids.size());
    if (i <= q.index || j <= q.index || i >= n || j >= n || i == j) return;
    std::swap(q.ids[static_cast<std::size_t>(i)], q.ids[static_cast<std::size_t>(j)]);
}

void shuffleUpcoming(Queue& q, const std::function<int(int)>& rnd, bool wholeList) {
    if (wholeList && q.index > 0) {
        const std::string c = q.ids[static_cast<std::size_t>(q.index)];
        q.ids.erase(q.ids.begin() + q.index);
        q.ids.insert(q.ids.begin(), c);
        q.index = 0;
    }
    for (int i = static_cast<int>(q.ids.size()) - 1; i > q.index + 1; --i)
        std::swap(q.ids[static_cast<std::size_t>(i)], q.ids[static_cast<std::size_t>(q.index + 1 + rnd(i - q.index))]);
}

void restoreOrder(Queue& q, const std::vector<std::string>& order) {
    if (!q.current()) return;
    const std::string c = *q.current();
    std::vector<std::string> out;
    auto in = [](const std::vector<std::string>& v, const std::string& s) { return std::find(v.begin(), v.end(), s) != v.end(); };
    for (const auto& id : order) if (in(q.ids, id) && !in(out, id)) out.push_back(id);
    for (const auto& id : q.ids) if (!in(out, id)) out.push_back(id);
    q.ids = std::move(out);
    q.index = static_cast<int>(std::find(q.ids.begin(), q.ids.end(), c) - q.ids.begin());
}

Loop cycleLoop(Loop l) { return static_cast<Loop>((static_cast<int>(l) + 1) % 3); }

}  // namespace mx
