#pragma once

#include "DragTrace.h"
#include <juce_audio_processors/juce_audio_processors.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <functional>
#include <limits>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace wfaw::ui
{
struct ParameterEdit
{
    juce::RangedAudioParameter* parameter;
    float before, after;
    std::span<const float> recentGraphValues{};
};

inline bool matchesParameterValue(const juce::RangedAudioParameter& parameter, float first, float second) noexcept
{
    // Continuous host parameters pass through both normalized and physical float
    // storage. Keep discrete comparisons exact, and allow only normalization noise.
    return first == second || (!parameter.isDiscrete()
        && std::abs(first - second) <= 4.0f * std::numeric_limits<float>::epsilon());
}

inline bool matchesEditInput(const ParameterEdit& edit, float observed) noexcept
{
    return matchesParameterValue(*edit.parameter, edit.before, observed)
        || std::any_of(edit.recentGraphValues.begin(), edit.recentGraphValues.end(), [&](float previous)
                       { return matchesParameterValue(*edit.parameter, previous, observed); });
}

class EditorEdits
{
public:
    using Changes = std::vector<ParameterEdit>;
    using Apply = std::function<bool(std::span<ParameterEdit>, std::uint64_t)>;

    EditorEdits(Apply applyEdits, DragTrace& diagnosticTrace)
        : apply(std::move(applyEdits)), trace(diagnosticTrace) {}
    ~EditorEdits() { endGestures("EditorEdits.destroy"); }

    void synchronize(std::uint64_t current)
    {
        if (current == revision)
            return;
        trace.record({"edits.revision", "EditorEdits.synchronize", -1, static_cast<std::int64_t>(revision),
                      static_cast<std::int64_t>(current)});
        endGestures("EditorEdits.synchronize");
        undo.clear();
        redo.clear();
        revision = current;
    }

   #if WFAW_SATURATION_CANDIDATES
    juce::UndoManager* sharedHistory = nullptr;
   #endif
    void beginGraphDrag() { graphDrag = true; }

    std::optional<float> graphValue(const juce::RangedAudioParameter& parameter) const
    {
        if (!graphDrag)
            return std::nullopt;
        const auto it = std::find_if(active.begin(), active.end(), [&](const auto& item)
                                     { return item.edit.parameter == &parameter; });
        if (it == active.end() || !matchesEditInput(it->expected(), parameter.getValue()))
            return std::nullopt;
        return it->edit.after;
    }

    bool update(Changes changes)
    {
        std::erase_if(changes, [](const auto& edit) { return edit.before == edit.after; });
        if (changes.empty() && !graphDrag)
            return true;

        if (!matchesActive("EditorEdits.update"))
        {
            finish(false);
            return false;
        }

        if (changes.empty())
            return true;

        for (const auto& edit : changes)
        {
            if (findActive(edit.parameter) != active.end())
                continue;
            active.push_back({{edit.parameter, edit.before, edit.before}});
            if (graphDrag)
                active.back().remember(edit.before);
            edit.parameter->beginChangeGesture();
        }

        if (graphDrag)
            for (auto& edit : changes)
            {
                const auto expected = findActive(edit.parameter)->expected();
                edit.before = expected.before;
                edit.recentGraphValues = expected.recentGraphValues;
            }

        if (!apply(changes, revision))
        {
            trace.record({"edits.apply-rejected", "EditorEdits.update"});
            finish(false);
            return false;
        }

        for (const auto& edit : changes)
        {
            auto& item = *findActive(edit.parameter);
            item.edit.after = edit.after;
            if (graphDrag)
                item.remember(edit.after);
        }
        return true;
    }

    void finish(bool record = true)
    {
        const bool graph = graphDrag;
        if (record && graph)
            record = reconcileGraphEnd();
        auto edits = endGestures(record ? "EditorEdits.finish" : "EditorEdits.reject");
        std::erase_if(edits, [](const auto& edit) { return edit.before == edit.after; });
        if (!record || (!graph && !matches(edits, true, "EditorEdits.finish")))
        {
            undo.clear();
            redo.clear();
            return;
        }
        if (!edits.empty())
        {
           #if WFAW_SATURATION_CANDIDATES
            if (sharedHistory)
            {
                sharedHistory->beginNewTransaction("EQ / global");
                sharedHistory->perform(new CompletedEdit(*this, std::move(edits)));
                sharedHistory->beginNewTransaction();
                return;
            }
           #endif
            if (undo.size() == 64)
                undo.erase(undo.begin());
            undo.push_back(std::move(edits));
            redo.clear();
        }
    }

    void cancel()
    {
        if (!matchesActive("EditorEdits.cancel"))
        {
            finish(false);
            return;
        }

        Changes reverse;
        for (const auto& item : active)
        {
            auto edit = item.expected();
            edit.after = item.edit.before;
            reverse.push_back(edit);
        }
        const auto restored = reverse.empty() || apply(reverse, revision);
        endGestures("EditorEdits.cancel");
        if (!restored)
        {
            undo.clear();
            redo.clear();
        }
    }

    bool canUndo() const { return !undo.empty(); }
    bool canRedo() const { return !redo.empty(); }

    void step(bool forward)
    {
        finish();
        auto& from = forward ? redo : undo;
        auto& to = forward ? undo : redo;
        if (from.empty())
            return;

        if (replay(from.back(), forward))
        {
            to.push_back(std::move(from.back()));
            from.pop_back();
        }
        else
        {
            undo.clear();
            redo.clear();
        }
    }

private:
    bool replay(Changes& recorded, bool forward)
    {
        auto changes = recorded;
        if (!forward)
            for (auto& edit : changes)
                std::swap(edit.before, edit.after);
        for (const auto& edit : changes)
            edit.parameter->beginChangeGesture();
        const bool ok = apply(changes, revision);
        for (const auto& edit : changes)
            edit.parameter->endChangeGesture();
        if (ok)
        {
            for (std::size_t i = 0; i < changes.size(); ++i)
            {
                auto& edit = recorded[i];
                auto& appliedValue = forward ? edit.after : edit.before;
                appliedValue = changes[i].after;
            }
        }
        return ok;
    }

   #if WFAW_SATURATION_CANDIDATES
    // The gesture already sent host changes. Only replay on Undo or subsequent Redo.
    struct CompletedEdit final : juce::UndoableAction
    {
        EditorEdits& target;
        Changes recorded;
        const std::uint64_t revisionAtEdit;
        bool initial = true;

        CompletedEdit(EditorEdits& owner, Changes changes)
            : target(owner), recorded(std::move(changes)), revisionAtEdit(owner.revision) {}
        bool perform() override { return std::exchange(initial, false) || run(true); }
        bool undo() override { return run(false); }
        bool run(bool forward)
        {
            return target.revision == revisionAtEdit && target.replay(recorded, forward);
        }
        int getSizeInUnits() override { return int(sizeof(*this) + recorded.size() * sizeof(ParameterEdit)); }
    };
   #endif

    struct ActiveEdit
    {
        ParameterEdit edit;
        // Only this gesture's baseline and most recent committed values. An
        // identical host automation value has no provenance in JUCE's API.
        std::array<float, 16> recent{};
        std::size_t count = 0, next = 0;

        void remember(float value)
        {
            recent[next] = value;
            next = (next + 1) % recent.size();
            count = std::min(count + 1, recent.size());
        }

        ParameterEdit expected() const
        {
            return {edit.parameter, edit.after, edit.after, {recent.data(), count}};
        }
    };

    std::vector<ActiveEdit>::iterator findActive(juce::RangedAudioParameter* parameter)
    {
        return std::find_if(active.begin(), active.end(),
                            [parameter](const auto& item) { return item.edit.parameter == parameter; });
    }

    bool matchesActive(const char* path)
    {
        for (const auto& item : active)
        {
            const auto edit = item.expected();
            const auto observed = edit.parameter->getValue();
            if (matchesParameterValue(*edit.parameter, edit.before, observed))
                continue;
            if (matchesEditInput(edit, observed))
            {
                trace.record({"parameter.graph-echo", path, edit.parameter->getParameterIndex(), 0, 0,
                              edit.before, observed});
                continue;
            }
            trace.record({"parameter.conflict", path, edit.parameter->getParameterIndex(), 0, 0,
                          edit.before, observed});
            return false;
        }
        return true;
    }

    bool reconcileGraphEnd()
    {
        if (!matchesActive("EditorEdits.graph-release"))
            return false;
        Changes stale;
        for (const auto& item : active)
        {
            const auto edit = item.expected();
            const auto observed = edit.parameter->getValue();
            if (!matchesParameterValue(*edit.parameter, edit.after, observed))
                stale.push_back(edit);
        }
        if (stale.empty())
            return true;
        trace.record({"edits.graph-reconcile", "EditorEdits.graph-release", -1,
                      static_cast<std::int64_t>(stale.size())});
        return apply(stale, revision) && matchesActive("EditorEdits.graph-reconcile");
    }

    bool matches(const Changes& edits, bool after, const char* path)
    {
        return std::all_of(edits.begin(), edits.end(), [&](const auto& edit)
        {
            const auto expected = after ? edit.after : edit.before;
            const auto observed = edit.parameter->getValue();
            if (matchesParameterValue(*edit.parameter, observed, expected))
                return true;
            trace.record({"parameter.conflict", path, edit.parameter->getParameterIndex(), 0, 0,
                          expected, observed});
            return false;
        });
    }

    Changes endGestures(const char* path)
    {
        auto ended = std::exchange(active, {});
        graphDrag = false;
        if (!ended.empty())
            trace.record({"edits.end-gestures", path, -1, static_cast<std::int64_t>(ended.size())});
        Changes edits;
        edits.reserve(ended.size());
        for (const auto& item : ended)
        {
            item.edit.parameter->endChangeGesture();
            edits.push_back(item.edit);
        }
        return edits;
    }

    Apply apply;
    DragTrace& trace;
    std::vector<ActiveEdit> active;
    std::vector<Changes> undo, redo;
    std::uint64_t revision = 0;
    bool graphDrag = false;
};
} // namespace wfaw::ui
