// The part of NodeGraph that runs on the audio thread.
#include "engine/node_graph.h"

namespace react2ap {
namespace {

// Blocks keep running this long after their tail. It outlasts every fade inside a block, and keeps
// zero crossings in very small buffers from counting as silence.
constexpr double sleepDelaySeconds = 0.25;
// Blocks with an endless tail stop once their output has been silent this long.
constexpr double endlessSilenceSeconds = 1;

void blend(const AudioView& wet, const AudioView& dry, const BypassSwitch& bypass, const OutputView& out, int frames) {
    for (size_t c = 0; c < static_cast<size_t>(out.channelCount); ++c)
        for (int i = 0; i < frames; ++i) {
            const float amount = bypass.wet(i);
            out.channels[c][i] = dry.channels[c][i] + (wet.channels[c][i] - dry.channels[c][i]) * amount;
        }
}

}  // namespace

// Everything else is cleared when a node starts to run or a port is used again.
void NodeGraph::clear() {
    for (auto& n : nodes) {
        n.needed = n.running = n.started = false;
        n.quietInput = n.quietOutput = 0;
        for (auto& port : n.inputs) port.used = false;
        if (n.midiOutput) {
            n.block->reset();
            n.midiOutput->reset();
        }
        if (n.isListening()) {
            n.block->reset();
            n.source->count = 0;
            n.source->listening = false;
        }
    }
}

void NodeGraph::beginBuffer() {
    for (auto& n : nodes)
        if (n.midiOutput) n.midiOutput->beginBuffer();
}

void NodeGraph::restartSources() {
    for (auto& n : nodes) {
        if (n.source) {
            n.block->reset();
            n.source->count = 0;
            n.source->next = 0;
            n.source->heard = 0;
        }
        for (auto& subgraph : n.subgraphs) subgraph->restartSources();
    }
}

void NodeGraph::restart() {
    fresh = true;
    restartSources();
}

void NodeGraph::setVoice(const Voice* newVoice) {
    voice = newVoice;
    for (auto& n : nodes)
        for (auto& subgraph : n.subgraphs) subgraph->setVoice(newVoice);
}

bool NodeGraph::hasEnvelope() const {
    return std::any_of(nodes.begin(), nodes.end(), [](const RuntimeNode& n) {
        return (n.node->type == "envelope" && n.source->used) || (!n.subgraphs.empty() && n.subgraphs[0]->hasEnvelope());
    });
}

bool NodeGraph::playsOn() const {
    return std::any_of(nodes.begin(), nodes.end(), [&](const RuntimeNode& n) {
        // Before the first call it is not known yet which nodes are needed. Those that are skipped never end.
        if (!n.block || (!fresh && !n.needed) || wantsBypass(n)) return false;
        return n.block->playsOn() || (!n.subgraphs.empty() && n.subgraphs[0]->playsOn());
    });
}

AudioView NodeGraph::process(const AudioView& input, int start, int frames) {
    if (fresh) clear();

    const auto out = result.output();
    bool silent = true;
    for (int done = 0; done < frames;) {
        updateSettings(start + done, 1);
        if (fresh || phase == 0) findNeededNodes(true);
        fresh = false;
        const int count = isSwitching() ? std::min(frames - done, controlInterval - phase) : frames - done;
        updateSettings(start + done, count);

        AudioView piece{{input.channels[0] + done, input.channels[1] + done}, channels, false};
        const auto level = measure(piece, count);
        if (level.silent || !level.finite) piece = silence(channels);
        for (auto& n : nodes)
            if (n.isInput()) n.outputs[0] = piece;
        run(count);

        for (const auto& n : nodes) {
            if (!n.isOutput()) continue;
            const auto& view = n.outputs[0];
            silent = silent && view.silent;
            if (channels == 1 && view.channelCount == 2) {
                for (int i = 0; i < count; ++i)
                    out.channels[0][done + i] = (view.channels[0][i] + view.channels[1][i]) * 0.5f;
            } else {
                for (size_t c = 0; c < static_cast<size_t>(channels); ++c)
                    std::copy_n(view.channels[c], count, out.channels[c] + done);
            }
        }
        done += count;
    }
    return silent ? silence(channels) : result.view();
}

bool NodeGraph::hasMovingWholeNumbers() const {
    return std::any_of(nodes.begin(), nodes.end(), [&](const RuntimeNode& n) {
        if (!n.subgraphs.empty() && n.subgraphs[0]->hasMovingWholeNumbers()) return true;
        return std::any_of(n.bindings.begin(), n.bindings.end(), [&](const Binding& binding) {
            return binding.parameter && binding.spec->kind != SettingKind::float_ &&
                   timeline.store.isMoving(*binding.parameter);
        });
    });
}

void NodeGraph::findNeededNodes(bool anyNeeded) {
    for (auto& n : nodes) {
        if (n.midiOutput) {
            n.midiBypassed = wantsBypass(n);
            continue;
        }
        const bool wasNeeded = n.needed;
        n.needed = n.alwaysNeeded && anyNeeded && (!n.source || !n.inputs.empty());
        if (!wasNeeded) {
            n.running = n.started = false;
            if (n.isGenerator() && n.canBypass()) n.bypass.snap(wantsBypass(n));
        }
        // A sleeping block has nothing to fade.
        if (n.block && !n.running && n.block->isSwitching()) n.block->reset();
    }
    for (auto n = nodes.rbegin(); n != nodes.rend(); ++n) {
        for (size_t p = 0; p < n->inputs.size(); ++p) {
            auto& port = n->inputs[p];
            const bool used = n->needed && (!n->block || (n->canBypass() && p == 0) || n->block->usesInput(p));
            for (auto& source : port.sources) {
                if (used) nodes[source.node].needed = true;
                if (used && !port.used) source.delay.reset();
            }
            if (p == 0 && n->canBypass() && used && !port.used) {
                n->bypassDelay.reset();
                n->bypass.snap(wantsBypass(*n));
            }
            port.used = used;
        }
        if (n->block && n->needed && n->canBypass()) n->bypass.update(wantsBypass(*n));
    }
}

bool NodeGraph::isSwitching() const {
    return std::any_of(nodes.begin(), nodes.end(), [](const RuntimeNode& n) {
        return n.needed && n.block && (n.bypass.isSwitching() || n.block->isSwitching());
    });
}

void NodeGraph::run(int frames) {
    for (auto& n : nodes) {
        if (n.late) updateNode(n, frames);
        if (n.isInput()) continue;
        if (n.isMidiBus) {
            gatherMidi(n);
            continue;
        }
        if (n.midiOutput) {
            runMidiBlock(n, frames);
            continue;
        }
        if (n.isGenerator()) gatherMidi(n);
        processNode(n, frames);
    }
}

void NodeGraph::runMidiBlock(RuntimeNode& n, int frames) {
    gatherMidi(n);
    n.midiOutput->beginChunk();
    auto args = argsFor(n, frames);
    args.midiOutput = n.midiOutput.get();
    args.bypassed = n.midiBypassed;
    n.block->process(args);
    const auto sent = n.midiOutput->events();
    n.midi.assign(sent.begin(), sent.end());
    n.running = !n.block->isResting();
}

void NodeGraph::gatherMidi(RuntimeNode& n) const {
    n.midi.clear();
    for (const size_t source : n.midiSources)
        for (const auto& event : nodes[source].midi) insertInOrder(n.midi, event);
}

void NodeGraph::silenceOutputs(RuntimeNode& n) const {
    std::fill(n.outputs.begin(), n.outputs.end(), silence(n.outputChannels));
}

AudioView NodeGraph::gather(InputPort& port, int frames) {
    AudioView total = silence(port.channels);
    if (!port.used) return total;
    bool summed = false;
    for (auto& source : port.sources) {
        const auto view = source.delay.run(nodes[source.node].outputs[source.port], frames);
        if (view.silent) continue;
        if (total.silent) {
            total = view;
            continue;
        }
        const auto sum = port.sum.output();
        for (size_t c = 0; c < static_cast<size_t>(port.channels); ++c) {
            const float* a = summed ? sum.channels[c] : total.channels[c];
            for (int i = 0; i < frames; ++i) sum.channels[c][i] = a[i] + view.channels[c][i];
        }
        total = port.sum.view();
        summed = true;
    }
    total.channelCount = port.channels;
    return total;
}

void NodeGraph::processNode(RuntimeNode& n, int frames) {
    silenceOutputs(n);
    if (!n.needed) {
        n.running = n.started = false;
        if (n.isListening()) listen(n, frames);
        return;
    }
    bool silent = true;
    for (size_t p = 0; p < n.inputs.size(); ++p) {
        n.views[p] = gather(n.inputs[p], frames);
        silent = silent && n.views[p].silent;
    }
    if (!n.block) {
        if (!silent) n.outputs[0] = n.views[0];
        return;
    }

    const bool bypassable = n.canBypass();
    if (n.isListening()) {
        listen(n, frames);
    } else if (!bypassable || n.bypass.needsProcessing()) {
        runBlock(n, silent, frames);
    } else {
        n.running = n.started = false;
        n.block->sleep(true);
    }
    if (n.block->passesInput()) {
        // Bypassing only stops the measuring.
        if (!silent) n.outputs[0] = n.views[0];
        if (bypassable) n.bypass.advance(frames);
        return;
    }
    if (!bypassable) return;

    const auto dry = n.inputs.empty() ? silence(n.outputChannels) : n.bypassDelay.run(n.views[0], frames);
    if (!n.bypass.isActive()) {
        // The first output carries the input, so that the outputs still add up to it.
        for (size_t o = 0; o < n.outputs.size(); ++o) {
            const auto passed = o == 0 ? dry : silence(n.outputChannels);
            blend(n.outputs[o], passed, n.bypass, n.outputViews[o], frames);
            n.outputs[o] = passed.silent && n.outputs[o].silent ? silence(n.outputChannels) : n.buffers[o].view();
        }
    }
    n.bypass.advance(frames);
}

// Lets a source in use hear its input, silent or not, and takes its values at the grid points of the
// chunk. The first two are known already. Never counts as running, which would keep the engine awake.
void NodeGraph::listen(RuntimeNode& n, int frames) {
    auto& source = *n.source;
    const auto end = static_cast<size_t>((phase + frames + controlInterval - 1) / controlInterval + 1);
    if (n.needed && !wantsBypass(n)) {
        auto args = argsFor(n, frames);
        args.heard = source.points.data() + 1;
        n.block->process(args);
        source.listening = true;
    } else {
        if (source.listening) n.block->reset();
        source.listening = false;
        n.block->sleep(true);
        std::fill(source.points.begin() + 2, source.points.begin() + static_cast<std::ptrdiff_t>(std::max<size_t>(end, 2)), 0.0);
    }
    source.count = end;
    source.next = source.first + static_cast<int64_t>(end);
    source.latest.store(static_cast<float>(source.points[end - 1]), std::memory_order_relaxed);
}

ProcessArgs NodeGraph::argsFor(const RuntimeNode& n, int frames) const {
    const double beatsPerSample = timeline.beatsPerSample / factor;
    auto beat = timeline.beat;
    if (beat) *beat += beatsPerSample * chunkStart;
    return {.inputs = n.views,
            .outputs = n.outputViews,
            .frames = frames,
            .phase = phase,
            .start = chunkStart,
            .position = timeline.position * factor + chunkStart,
            .offline = timeline.offline,
            .beat = beat,
            .beatsPerSample = beatsPerSample,
            .midi = n.midi,
            .pitch = voice ? &pitch : nullptr};
}

void NodeGraph::runBlock(RuntimeNode& n, bool silent, int frames) {
    if (n.isGenerator()) {
        // One that rests keeps its state, such as the position of the pitch wheel.
        if (!n.started) n.block->reset();
        n.started = true;
        n.running = !n.midi.empty() || !n.block->isResting();
    } else if (!silent) {
        if (!n.running) n.block->reset();
        n.running = true;
        n.quietInput = n.lastTail = 0;
    } else if (n.running && hasFaded(n)) {
        n.running = false;
    }
    if (!n.running) return n.block->sleep(false);

    n.block->process(argsFor(n, frames));
    if (n.block->passesInput()) {
        if (silent) n.quietInput += frames;
        return;
    }
    bool finite = true;
    for (size_t o = 0; o < n.outputs.size(); ++o) {
        const auto level = measure(n.buffers[o].view(), frames);
        finite = finite && level.finite;
        if (!level.silent) n.outputs[o] = n.buffers[o].view();
    }
    if (!finite) {
        n.block->reset();
        silenceOutputs(n);
    }
    if (silent) n.quietInput += frames;
    n.quietOutput = n.isSilent() ? n.quietOutput + frames : 0;
}

bool NodeGraph::hasFaded(RuntimeNode& n) const {
    const auto blockTail = n.spec->tail == TailKind::infinite ? infiniteTail : n.block->tailSamples();
    // What the longer tail has kept alive only starts to fade at the new rate now.
    if (blockTail < n.lastTail) n.quietInput = 0;
    n.lastTail = blockTail;
    if (blockTail == infiniteTail) {
        if (n.block->holdsSound()) return false;
        // A long delay inside a loop can hold sound while the output is silent.
        if (!n.subgraphs.empty() && !n.subgraphs[0]->isIdle()) return false;
        return static_cast<double>(std::min(n.quietInput, n.quietOutput)) >= endlessSilenceSeconds * sampleRate;
    }
    const auto rest = n.quietInput - n.block->latencySamples() - blockTail;
    return static_cast<double>(rest) >= sleepDelaySeconds * sampleRate;
}

bool NodeGraph::isIdle() const {
    return std::all_of(nodes.begin(), nodes.end(), [](const RuntimeNode& n) {
        if (n.running || !n.isSilent()) return false;
        if (n.needed && n.canBypass() && n.bypassDelay.pending()) return false;
        return std::all_of(n.inputs.begin(), n.inputs.end(), [](const InputPort& port) {
            return !port.used || std::none_of(port.sources.begin(), port.sources.end(),
                                              [](const Source& source) { return source.delay.pending(); });
        });
    });
}

int64_t NodeGraph::tailSamples() {
    int64_t longest = 0;
    for (auto& n : nodes) {
        n.tail = 0;
        for (const auto& port : n.inputs)
            for (const auto& source : port.sources) n.tail = std::max(n.tail, nodes[source.node].tail);
        if (n.block) {
            const auto own = n.spec->tail == TailKind::infinite ? infiniteTail : n.block->tailSamples();
            n.tail = own == infiniteTail || n.tail == infiniteTail ? infiniteTail : n.tail + own;
        } else if (n.isOutput()) {
            longest = std::max(longest, n.tail);
        }
    }
    return longest;
}

}  // namespace react2ap
