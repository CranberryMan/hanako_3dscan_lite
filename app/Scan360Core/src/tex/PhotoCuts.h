#pragma once
#include <Eigen/Core>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <limits>
#include <vector>

namespace scan360::tex {

// 마디를 두 쪽으로 나누는 가장 싼 방법 (최소 절단, Dinic). 면은 이웃이 셋뿐이라 이만하면 빠르다
class MinCut {
public:
    explicit MinCut(size_t nodes) : first_(nodes + 2, -1), source_(static_cast<int>(nodes)), sink_(source_ + 1) {}

    // a는 남고 b만 옮기면 there, a만 옮기고 b는 남으면 back을 문다
    void Link(int a, int b, int there, int back) {
        Arc(a, b, there);
        Arc(b, a, back);
    }

    void Pay(int a, int stay, int move) {
        if (stay > move) Link(a, sink_, stay - move, 0);
        if (move > stay) Link(source_, a, move - stay, 0);
    }

    // → 마디마다 1 = 옮긴다
    std::vector<uint8_t> Solve() {
        std::vector<int> path;
        while (Reach()) {
            at_ = first_;
            path.clear();
            for (int u = source_;;) {
                if (u == sink_) {
                    int flow = std::numeric_limits<int>::max();
                    for (const int e : path) flow = std::min(flow, arcs_[e].room);
                    size_t full = path.size();
                    for (size_t k = path.size(); k-- > 0;) {
                        arcs_[path[k]].room -= flow;
                        arcs_[path[k] ^ 1].room += flow;
                        if (!arcs_[path[k]].room) full = k;
                    }
                    u = arcs_[path[full] ^ 1].to;
                    path.resize(full);
                    continue;
                }
                int& e = at_[u];
                while (e >= 0 && !(arcs_[e].room > 0 && level_[arcs_[e].to] == level_[u] + 1)) e = arcs_[e].next;
                if (e >= 0) {
                    path.push_back(e);
                    u = arcs_[e].to;
                } else if (u == source_) {
                    break;
                } else {
                    level_[u] = -1;  // 막다른 곳
                    u = arcs_[path.back() ^ 1].to;
                    path.pop_back();
                }
            }
        }
        std::vector<uint8_t> moved(static_cast<size_t>(source_));
        for (size_t i = 0; i < moved.size(); ++i) moved[i] = level_[i] < 0;
        return moved;
    }

private:
    struct ArcTo {
        int to, next, room;
    };

    void Arc(int from, int to, int room) {
        arcs_.push_back({to, first_[from], room});
        first_[from] = static_cast<int>(arcs_.size()) - 1;
    }

    bool Reach() {
        level_.assign(first_.size(), -1);
        level_[source_] = 0;
        std::vector<int> now{source_}, next;
        for (; !now.empty(); now.swap(next)) {
            next.clear();
            for (const int u : now)
                for (int e = first_[u]; e >= 0; e = arcs_[e].next)
                    if (const int to = arcs_[e].to; arcs_[e].room > 0 && level_[to] < 0) level_[to] = level_[u] + 1, next.push_back(to);
        }
        return level_[sink_] >= 0;
    }

    std::vector<ArcTo> arcs_;
    std::vector<int> first_, level_, at_;
    int source_, sink_;
};

// 이어진 면은 되도록 같은 사진으로. 면을 하나씩 바꿔 보면 여럿이 함께 바뀌어야 나아지는 곳(입처럼 작은 무늬)에서 멈춘다.
// 사진 하나를 놓고 그 사진으로 바꿀 면을 한꺼번에 고르면 최소 절단이 되어 가장 좋은 답이 나온다. → 사진이 바뀐 면의 수
template <class Candidates, class Adjacency>
size_t JoinPhotos(const Candidates& cands, const Adjacency& adj, const std::vector<Eigen::Vector3f>& normals,
                  std::vector<int>& label, const std::function<void()>& check) {
    constexpr float kOne = 4096, kSame = .92f, kLeast = .32f;  // 이웃과 같은 사진일 때 얻는 몫, 가장 또렷한 사진의 이만큼은 되어야 쓴다
    struct Choice {
        uint32_t face;
        int cost;
    };
    std::vector<std::vector<Choice>> takes;
    std::vector<int> now(label.size(), 0), node(label.size(), -1);
    for (size_t f = 0; f < label.size(); ++f) {
        if (label[f] < 0) continue;
        float top = 0;
        for (const auto& c : cands[f]) top = std::max(top, c.score);
        if (!(top > 0)) continue;
        for (const auto& c : cands[f]) {
            const int cost = static_cast<int>((1 - c.score / top) * kOne);
            if (c.view == label[f]) now[f] = cost;
            if (c.score < kLeast * top) continue;
            if (takes.size() <= static_cast<size_t>(c.view)) takes.resize(c.view + 1);
            takes[c.view].push_back({static_cast<uint32_t>(f), cost});
        }
    }
    size_t changed = 0;
    std::vector<Choice> open;
    std::vector<int> stay, move;
    for (int round = 0; round < 3; ++round) {
        size_t moved = 0;
        for (int view = 0; view < static_cast<int>(takes.size()); ++view) {
            check();
            open.clear();
            for (const Choice& c : takes[view])
                if (label[c.face] != view) node[c.face] = static_cast<int>(open.size()), open.push_back(c);
            if (open.empty()) continue;
            MinCut cut(open.size());
            stay.assign(open.size(), 0), move.assign(open.size(), 1);  // 같은 값이면 그대로 둔다
            for (int i = 0; i < static_cast<int>(open.size()); ++i) {
                const uint32_t f = open[i].face;
                stay[i] += now[f], move[i] += open[i].cost;
                for (const uint32_t g : adj[f]) {
                    const int w = static_cast<int>(kSame * kOne * std::max(0.f, normals[f].dot(normals[g])));
                    if (!w || label[g] < 0) continue;
                    if (const int j = node[g]; j < 0) {
                        if (label[g] == view) stay[i] += w;
                        else if (label[g] == label[f]) move[i] += w;
                    } else if (i < j) {
                        if (label[g] == label[f]) cut.Link(i, j, w, w);
                        else stay[j] += w, cut.Link(i, j, w, 0);  // 지금도 갈라져 있다: 둘 다 옮겨야만 붙는다
                    }
                }
            }
            for (int i = 0; i < static_cast<int>(open.size()); ++i) cut.Pay(i, stay[i], move[i]);
            const auto side = cut.Solve();
            for (size_t i = 0; i < open.size(); ++i) {
                node[open[i].face] = -1;
                if (side[i]) label[open[i].face] = view, now[open[i].face] = open[i].cost, ++moved;
            }
        }
        changed += moved;
        if (!moved) break;
    }
    return changed;
}

}  // namespace scan360::tex
