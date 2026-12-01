// madronalib: a C++ framework for DSP applications.
// Copyright (c) 2020-2022 Madrona Labs LLC. http://www.madronalabs.com
// Distributed under the MIT license: http://madrona-labs.mit-license.org/

#include <atomic>
#include <thread>
#include <vector>

#include "catch.hpp"
#include "madronalib.h"

using namespace ml;

namespace
{
// A value no process() run would ever produce, so "left unwritten" is
// distinguishable from "written as silence".
constexpr float kPoison = -12345.f;

// passthrough, so output content can be checked against input
void passThrough(AudioContext* c)
{
  c->outputs[0] = c->inputs[0];
  c->outputs[1] = c->inputs[1];
}

// Run one host callback of nFrames and return how many output samples the
// context left untouched.
int unwrittenSamples(AudioContext& ctx, int nFrames)
{
  std::vector<float> inL(nFrames, 0.25f), inR(nFrames, 0.25f);
  std::vector<float> outL(nFrames, kPoison), outR(nFrames, kPoison);

  const float* ins[2] = {inL.data(), inR.data()};
  float* outs[2] = {outL.data(), outR.data()};

  ctx.process(ins, outs, nFrames, passThrough);

  int n = 0;
  for (int i = 0; i < nFrames; ++i)
  {
    if (outL[i] == kPoison) n++;
    if (outR[i] == kPoison) n++;
  }
  return n;
}
}  // namespace

// process() refuses any block larger than the buffers it was given, returning
// without writing anything at all. A host that asks for more than the default
// therefore gets its output buffer back untouched -- not silence, but whatever
// was in it. clap-validator's process-varying-block-sizes catches this as
// "the sample at output port 0, channel 0, and sample index 0 was left
// unwritten" when the block reaches 16384.
TEST_CASE("madronalib/core/audiocontext/default_block_sizes", "[audiocontext]")
{
  for (int n : {1, 17, 64, 100, 512, 1024, 4095, (int)kMaxIOFramesDefault})
  {
    AudioContext ctx(2, 2);
    ctx.setSampleRate(48000);
    REQUIRE(unwrittenSamples(ctx, n) == 0);
  }
}


TEST_CASE("madronalib/core/audiocontext/large_block_sizes", "[audiocontext]")
{
  for (int n : {(int)kMaxIOFramesDefault + 1, 8192, 16384})
  {
    AudioContext ctx(2, 2);
    ctx.setSampleRate(48000);
    ctx.resizeBuffers(2, 2, n + kFramesPerBlock);
    ctx.clear();

    // twice, so a ring that only survives its first pass is caught
    REQUIRE(unwrittenSamples(ctx, n) == 0);
    REQUIRE(unwrittenSamples(ctx, n) == 0);
  }
}

// clear() primes the output with one block of zeros, giving a constant
// one-block delay. If the ring fits the host's block exactly, writing a
// full-size block clobbers that primed block and the delay silently becomes
// zero -- so the plugin's latency would depend on the host's buffer size.
TEST_CASE("madronalib/core/audiocontext/delay_is_block_size_independent",
          "[audiocontext]")
{
  auto measurePrimedZeros = [](int nFrames)
  {
    AudioContext ctx(2, 2);
    ctx.setSampleRate(48000);
    ctx.resizeBuffers(2, 2, nFrames + kFramesPerBlock);
    ctx.clear();

    // ramp starting at 1, so the primed zeros are unambiguous
    std::vector<float> inL(nFrames), inR(nFrames);
    for (int i = 0; i < nFrames; ++i) inL[i] = inR[i] = (float)(i + 1);

    std::vector<float> outL(nFrames, kPoison), outR(nFrames, kPoison);
    const float* ins[2] = {inL.data(), inR.data()};
    float* outs[2] = {outL.data(), outR.data()};
    ctx.process(ins, outs, nFrames, passThrough);

    int zeros = 0;
    while (zeros < nFrames && outL[zeros] == 0.f) zeros++;
    return zeros;
  };

  REQUIRE(measurePrimedZeros(512) == (int)kFramesPerBlock);
  REQUIRE(measurePrimedZeros((int)kMaxIOFramesDefault) == (int)kFramesPerBlock);
  REQUIRE(measurePrimedZeros(16384) == (int)kFramesPerBlock);
}

// setSampleRate() used to take an int, so a host running at a fractional rate
// left the context and the DSP class disagreeing: AudioContext saw 1234 while
// the plugin's own setSampleRate(double) saw 1234.5678. currentTime.sampleRate
// was already a double, so the truncation bought nothing. clap-validator
// exercises 1234.5678, 12345.678, 45678.901 and 123456.78.
TEST_CASE("madronalib/core/audiocontext/fractional_sample_rate", "[audiocontext]")
{
  AudioContext ctx(2, 2);

  for (double r : {1234.5678, 12345.678, 45678.901, 123456.78})
  {
    ctx.setSampleRate(r);
    REQUIRE(ctx.getSampleRate() == Approx(r));
  }
}

// ---- note-on filter ----
// A synth can refuse a note-on before it reaches a voice (an MTS-ESP master or
// a .kbm may leave a key unmapped). Only note-ons are filtered; the note-off
// for a key that never sounded is harmless.

namespace
{
struct FilterState
{
  int droppedKey{-1};
  int calls{0};
};

bool dropOneKey(void* context, const Event& e)
{
  auto* s = static_cast<FilterState*>(context);
  s->calls++;
  return e.sourceIdx == s->droppedKey;
}

Event noteEvent(EventType type, int key, int time = 0)
{
  Event e;
  e.type = type;
  e.channel = 1;
  e.sourceIdx = key;
  e.time = time;
  e.value1 = (float)key;
  e.value2 = (type == kNoteOn) ? 0.8f : 0.f;
  return e;
}

float gateEnd(AudioContext& ctx, int voice)
{
  return ctx.getInputVoice(voice).outputs.constRow(kGate)[kFramesPerBlock - 1];
}

void runBlock(AudioContext& ctx, const std::vector<Event>& events)
{
  for (const auto& e : events) ctx.addInputEvent(e);
  float outL[kFramesPerBlock]{}, outR[kFramesPerBlock]{};
  float* outs[2] = {outL, outR};
  ctx.process(nullptr, outs, kFramesPerBlock, [](AudioContext*) {});
}
}  // namespace

TEST_CASE("madronalib/core/audiocontext/note_on_filter_drops_notes", "[audiocontext]")
{
  AudioContext ctx(0, 2);
  ctx.setSampleRate(48000);
  ctx.setInputPolyphony(1);

  FilterState state;
  state.droppedKey = 60;
  ctx.setNoteOnFilter(dropOneKey, &state);

  // the filtered key never starts a voice
  runBlock(ctx, {noteEvent(kNoteOn, 60)});
  REQUIRE(gateEnd(ctx, 0) == 0.f);
  REQUIRE(state.calls == 1);

  // its note-off is not offered to the filter and does no harm
  runBlock(ctx, {noteEvent(kNoteOff, 60)});
  REQUIRE(state.calls == 1);

  // another key plays as usual
  runBlock(ctx, {noteEvent(kNoteOn, 62)});
  REQUIRE(gateEnd(ctx, 0) > 0.f);

  // removing the filter lets the key through
  ctx.setNoteOnFilter(nullptr, nullptr);
  runBlock(ctx, {noteEvent(kNoteOff, 62), noteEvent(kNoteOn, 60, 1)});
  REQUIRE(gateEnd(ctx, 0) > 0.f);
  REQUIRE(state.calls == 2);
}

namespace
{
Event noteOnEvent(int key, float velocity)
{
  Event e;
  e.type = kNoteOn;
  e.channel = 1;
  e.sourceIdx = key;
  e.value1 = (float)key;
  e.value2 = velocity;
  return e;
}

Event controllerEvent(int number, float value)
{
  Event e;
  e.type = kController;
  e.channel = 1;
  e.sourceIdx = number;
  e.value1 = value;
  return e;
}

// run one block through the context with a process function that does nothing.
void runOneBlock(AudioContext& ctx)
{
  std::vector<float> outL(kFramesPerBlock, 0.f), outR(kFramesPerBlock, 0.f);
  float* outs[2] = {outL.data(), outR.data()};
  ctx.process(nullptr, outs, kFramesPerBlock, [](AudioContext*) {});
}
}  // namespace

// Events posted from another thread wait in a queue and join the channel at the
// start of the next process() call, so they are heard in its first block.
TEST_CASE("madronalib/core/audiocontext/posted_events_arrive_next_block", "[audiocontext]")
{
  AudioContext ctx(0, 2);
  ctx.setSampleRate(48000);
  ctx.setInputPolyphony(1);

  REQUIRE(ctx.postInputEvent(noteOnEvent(60, 0.5f)));
  runOneBlock(ctx);

  const VoiceControls& vc = ctx.getInputVoiceControls(0);
  REQUIRE(gateHasTransition(vc.rows[kCtlGate][0]));
  REQUIRE(gateLevelAfter(vc.rows[kCtlGate][0], false));
  REQUIRE(vc.rows[kCtlPitch][0] == Approx(60.f));

  // an out-of-range channel is refused rather than written anywhere
  REQUIRE_FALSE(ctx.postInputEvent(noteOnEvent(61, 0.5f), 7));
}

// A producer thread posting controller changes while the audio thread processes
// must never touch the event buffer itself. The last value posted before the final
// block is the one the channel holds afterwards.
TEST_CASE("madronalib/core/audiocontext/posted_events_from_another_thread", "[audiocontext]")
{
  AudioContext ctx(0, 2);
  ctx.setSampleRate(48000);
  ctx.setInputPolyphony(1);

  constexpr int kEvents = 20000;
  std::atomic<int> posted{0};
  std::thread producer([&]() {
    for (int i = 1; i <= kEvents; ++i)
    {
      // spin until the queue has room, as a real producer would drop or wait
      while (!ctx.postInputEvent(controllerEvent(1, i / float(kEvents))))
      {
        std::this_thread::yield();
      }
      posted = i;
    }
  });

  while (posted < kEvents) runOneBlock(ctx);
  producer.join();
  runOneBlock(ctx);

  REQUIRE(ctx.getInputControllerValues(0)[1] == Approx(1.f));
}

// A null external output means the host has nothing to receive that channel
// (a deactivated or narrowed port). The context must keep that channel's ring
// in step with the others, so when the host later supplies the channel it is
// aligned with its neighbours rather than lagging by a ring's worth of audio.
TEST_CASE("madronalib/core/audiocontext/null_output_channel_stays_in_step", "[audiocontext]")
{
  AudioContext ctx(2, 2);
  ctx.setSampleRate(48000);

  // a counter written identically to both channels, so alignment is checkable
  float counter = 0.f;
  auto ramp = [&counter](AudioContext* c) {
    for (int i = 0; i < kFramesPerBlock; ++i) c->outputs[0][i] = c->outputs[1][i] = counter + i;
    counter += kFramesPerBlock;
  };

  const int nFrames = 512;
  std::vector<float> inL(nFrames, 0.f), inR(nFrames, 0.f);
  std::vector<float> outL(nFrames), outR(nFrames);
  const float* ins[2] = {inL.data(), inR.data()};

  // long enough to fill any ring the default buffers could hold
  for (int call = 0; call < 64; ++call)
  {
    float* outs[2] = {outL.data(), nullptr};
    ctx.process(ins, outs, nFrames, ramp);
  }

  float* outs[2] = {outL.data(), outR.data()};
  ctx.process(ins, outs, nFrames, ramp);
  for (int i = 0; i < nFrames; ++i)
  {
    REQUIRE(outR[i] == outL[i]);
  }
}


// ================================================================
//  host position, and TempoLock following it
// ================================================================

namespace
{
constexpr double kTimeSr{48000.};
constexpr double kTimeBpm{120.};
constexpr double kBeatsPerBlock{kTimeBpm / 60. / kTimeSr * kFramesPerBlock};

// One block of host time for a playhead at a position in quarter notes.
void playBlock(AudioContext::ProcessTime& time, double position)
{
  time.setTimeAndRate(position, kTimeBpm, true);
  time.makeTimeSignals();
}

// The last output of a TempoLock following the playhead from start for a number of blocks.
float lockedPhase(TempoLock& lock, AudioContext::ProcessTime& time, double start, int blocks,
                  float ratio)
{
  float phase{0.f};
  for (int b = 0; b < blocks; ++b)
  {
    playBlock(time, start + b * kBeatsPerBlock);
    phase = lock(time.quarterNotesPosition, time.quarterNotesPerSample, time.running, ratio,
                 1.f / kTimeSr)[kFramesPerBlock - 1];
  }
  return phase;
}

float phaseDistance(float a, float b)
{
  float d = fabs(a - b);
  return std::min(d, 1.f - d);
}
}  // namespace

TEST_CASE("madronalib/core/audiocontext/position_follows_the_playhead", "[audiocontext]")
{
  AudioContext::ProcessTime time;
  time.sampleRate = kTimeSr;
  REQUIRE(!time.running);

  // from the first block of playback, anywhere in the song
  playBlock(time, 17.25);
  REQUIRE(time.running);
  REQUIRE(time.quarterNotesPosition == Approx(17.25));
  REQUIRE(time.quarterNotesPerSample == Approx(kBeatsPerBlock / kFramesPerBlock));

  // a host buffer of several blocks moves it at the tempo
  time.setTimeAndRate(17.25 + kBeatsPerBlock, kTimeBpm, true);
  for (int b = 0; b < 4; ++b) time.makeTimeSignals();
  REQUIRE(time.quarterNotesPosition == Approx(17.25 + 4 * kBeatsPerBlock));

  // and it follows a jump
  playBlock(time, 3.5);
  REQUIRE(time.quarterNotesPosition == Approx(3.5));

  // stopped
  time.setTimeAndRate(3.5, kTimeBpm, false);
  time.makeTimeSignals();
  REQUIRE(!time.running);
}

TEST_CASE("madronalib/core/audiocontext/tempolock_follows_position", "[audiocontext]")
{
  // at a slow ratio the phase depends on the beat of the song, not on where
  // playback started: one cycle each four beats, a little after beat 6
  const float ratio = 0.25f;
  {
    AudioContext::ProcessTime time;
    time.sampleRate = kTimeSr;
    TempoLock lock;
    const double end = 6. + 10 * kBeatsPerBlock;
    float phase = lockedPhase(lock, time, 6., 10, ratio);
    REQUIRE(phaseDistance(phase, static_cast<float>(fmod(end * ratio, 1.))) < 0.001f);
  }

  // a change of ratio does not jump: the phase moves no faster than double
  // speed, and arrives at the phase the position gives
  {
    AudioContext::ProcessTime time;
    time.sampleRate = kTimeSr;
    TempoLock lock;
    const int blocksBefore = 2000;
    float before = lockedPhase(lock, time, 0., blocksBefore, 1.f);

    const float newRatio = 0.5f;
    const float maxStep = static_cast<float>(kBeatsPerBlock * newRatio * 2.) + 1e-5f;
    float prev = before;
    double position = blocksBefore * kBeatsPerBlock;
    for (int b = 0; b < 6000; ++b)
    {
      playBlock(time, position);
      float phase = lock(time.quarterNotesPosition, time.quarterNotesPerSample, time.running,
                         newRatio, 1.f / kTimeSr)[kFramesPerBlock - 1];
      REQUIRE(phaseDistance(phase, prev) <= maxStep);
      prev = phase;
      position += kBeatsPerBlock;
    }
    // the last sample of the last block
    const double end = position - kBeatsPerBlock / kFramesPerBlock;
    REQUIRE(phaseDistance(prev, static_cast<float>(fmod(end * newRatio, 1.))) < 0.005f);
  }

  // a jump of the playhead does jump
  {
    AudioContext::ProcessTime time;
    time.sampleRate = kTimeSr;
    TempoLock lock;
    lockedPhase(lock, time, 0., 100, ratio);
    float phase = lockedPhase(lock, time, 10., 1, ratio);
    const double end = 10. + kBeatsPerBlock;
    REQUIRE(phaseDistance(phase, static_cast<float>(fmod(end * ratio, 1.))) < 0.001f);
  }

  // stopped: no output, and it starts again on the right phase
  {
    AudioContext::ProcessTime time;
    time.sampleRate = kTimeSr;
    TempoLock lock;
    lockedPhase(lock, time, 0., 100, ratio);
    time.setTimeAndRate(1., kTimeBpm, false);
    time.makeTimeSignals();
    auto y = lock(time.quarterNotesPosition, time.quarterNotesPerSample, time.running, ratio,
                  1.f / kTimeSr);
    REQUIRE(y[kFramesPerBlock - 1] == 0.f);
  }
}

// ================================================================
//  the beat phasor under hosts that vary their buffer sizes
// ================================================================

namespace
{
// One process call as a host makes it: the frame count, and the transport at
// the first frame.
struct HostCall
{
  int frames;
  double position;
  double bpm;
  bool playing;
};

// What a synth sees when it follows the beat phasor with a TempoLock, as Aalto's
// sequencer does.
struct ClockResult
{
  double lockCycles{0};    // cycles the TempoLock's output made
  double beatCycles{0};    // cycles the beat phasor made
  int backwardSteps{0};    // times the beat phasor went backwards while running
  int stoppedBlocks{0};    // blocks reading stopped
  int blocks{0};
  float lastBeatPhase{0};
};

// distance from a to b going forwards around the cycle
float forwardDistance(float a, float b)
{
  float d = b - a;
  if (d < 0.f) d += 1.f;
  return d;
}

ClockResult runHostCalls(const std::vector<HostCall>& calls, float ratio, double sr = kTimeSr)
{
  AudioContext ctx(0, 2);
  ctx.setSampleRate(sr);
  TempoLock lock;
  ClockResult r;
  float beat1{-1.f};
  float lock1{-1.f};

  std::vector<float> outL(kMaxIOFramesDefault), outR(kMaxIOFramesDefault);
  float* outs[2] = {outL.data(), outR.data()};

  for (const auto& call : calls)
  {
    ctx.updateTime(call.position, call.bpm, call.playing);
    ctx.process(nullptr, outs, call.frames, [&](AudioContext* c) {
      SignalBlock beat = c->getBeatPhase();
      SignalBlock clock = lock(beat, ratio, static_cast<float>(1. / sr));
      r.blocks++;
      if (beat[0] == -1.f)
      {
        r.stoppedBlocks++;
        beat1 = lock1 = -1.f;
        return;
      }
      for (int i = 0; i < kFramesPerBlock; ++i)
      {
        if (beat1 != -1.f)
        {
          // a step of more than half a cycle forwards is a step backwards
          float d = forwardDistance(beat1, beat[i]);
          if (d > 0.5f)
          {
            r.backwardSteps++;
            d -= 1.f;
          }
          r.beatCycles += d;
          r.lockCycles += forwardDistance(lock1, clock[i]);
        }
        beat1 = beat[i];
        lock1 = clock[i];
      }
      r.lastBeatPhase = beat[kFramesPerBlock - 1];
    });
  }
  return r;
}

// a small repeatable random number generator
struct TestRandom
{
  uint32_t state{12345};
  // a whole number in [lo, hi]
  int operator()(int lo, int hi)
  {
    state = state * 1664525u + 1013904223u;
    return lo + static_cast<int>((state >> 8) % static_cast<uint32_t>(hi - lo + 1));
  }
};

// A host playing from a position for a number of frames, at a steady tempo, cut
// into calls by a function that picks each frame count.
template <typename F>
std::vector<HostCall> playSteadily(double start, int totalFrames, F nextFrames,
                                   double bpm = kTimeBpm, double sr = kTimeSr)
{
  std::vector<HostCall> calls;
  int done = 0;
  while (done < totalFrames)
  {
    int frames = std::min<int>(nextFrames(), totalFrames - done);
    calls.push_back({frames, start + done * bpm / (60. * sr), bpm, true});
    done += frames;
  }
  return calls;
}

constexpr int kTestSeconds{20};
constexpr int kTestFrames{static_cast<int>(kTimeSr) * kTestSeconds};
constexpr double kTestBeats{kTestSeconds * kTimeBpm / 60.};

// The clock is right when the TempoLock made the cycles the tempo asks for and
// the phasor under it never stopped or went backwards.
void requireSteadyClock(const ClockResult& r, float ratio)
{
  INFO("lock cycles " << r.lockCycles << ", beat cycles " << r.beatCycles << ", backward steps "
                      << r.backwardSteps << ", stopped blocks " << r.stoppedBlocks);
  REQUIRE(r.backwardSteps == 0);
  REQUIRE(r.stoppedBlocks == 0);
  REQUIRE(r.beatCycles == Approx(kTestBeats).epsilon(0.01));
  REQUIRE(r.lockCycles == Approx(kTestBeats * ratio).epsilon(0.01));

  // and the phasor ends on the host's phase. These hosts start at 0, so the last
  // sample of the last block is one sample short of the frames processed.
  const double endPosition = (r.blocks * kFramesPerBlock - 1) * kTimeBpm / (60. * kTimeSr);
  REQUIRE(phaseDistance(r.lastBeatPhase, static_cast<float>(fmod(endPosition, 1.))) < 0.002f);
}
}  // namespace

TEST_CASE("madronalib/core/audiocontext/beat_phasor_steady_buffers", "[audiocontext]")
{
  // a host that sends the same buffer size every time, as most do
  for (int size : {64, 128, 512, 441, 1024})
  {
    for (float ratio : {1.f, 4.f})
    {
      INFO("buffer size " << size << ", ratio " << ratio);
      auto calls = playSteadily(0., kTestFrames, [&]() { return size; });
      requireSteadyClock(runHostCalls(calls, ratio), ratio);
    }
  }
}

TEST_CASE("madronalib/core/audiocontext/beat_phasor_variable_buffers", "[audiocontext]")
{
  // FL Studio cuts each audio buffer into pieces of any size
  for (float ratio : {1.f, 4.f})
  {
    INFO("ratio " << ratio);
    {
      INFO("pieces of 1 to 512");
      TestRandom rnd;
      auto calls = playSteadily(0., kTestFrames, [&]() { return rnd(1, 512); });
      requireSteadyClock(runHostCalls(calls, ratio), ratio);
    }
    {
      INFO("pieces of 1 to 63, all shorter than a block");
      TestRandom rnd;
      auto calls = playSteadily(0., kTestFrames, [&]() { return rnd(1, 63); });
      requireSteadyClock(runHostCalls(calls, ratio), ratio);
    }
    {
      INFO("mostly large buffers with an occasional short one");
      TestRandom rnd;
      auto calls = playSteadily(0., kTestFrames,
                                [&]() { return (rnd(0, 9) == 0) ? rnd(1, 40) : 512; });
      requireSteadyClock(runHostCalls(calls, ratio), ratio);
    }
  }
}

TEST_CASE("madronalib/core/audiocontext/beat_phasor_repeated_position", "[audiocontext]")
{
  // a call of no frames repeats the position of the call after it. It is not a stop.
  const float ratio = 4.f;
  auto steady = playSteadily(0., kTestFrames, []() { return 512; });
  std::vector<HostCall> calls;
  for (size_t i = 0; i < steady.size(); ++i)
  {
    if (i % 7 == 3) calls.push_back({0, steady[i].position, kTimeBpm, true});
    calls.push_back(steady[i]);
  }
  requireSteadyClock(runHostCalls(calls, ratio), ratio);
}

TEST_CASE("madronalib/core/audiocontext/beat_phasor_stops_and_jumps", "[audiocontext]")
{
  const float ratio = 1.f;
  TestRandom rnd;
  const int framesPerBeat = static_cast<int>(kTimeSr * 60. / kTimeBpm);

  // four beats from beat 8, then the playhead goes back to beat 8 for four more:
  // the phasor makes eight cycles and ends on a beat
  auto calls = playSteadily(8., framesPerBeat * 4, [&]() { return rnd(1, 512); });
  auto again = playSteadily(8., framesPerBeat * 4, [&]() { return rnd(1, 512); });
  calls.insert(calls.end(), again.begin(), again.end());
  auto r = runHostCalls(calls, ratio);
  REQUIRE(r.stoppedBlocks == 0);
  REQUIRE(r.beatCycles == Approx(8.).margin(0.05));
  REQUIRE(phaseDistance(r.lastBeatPhase, 0.f) < 0.01f);

  // stopped: the phasor reads -1
  std::vector<HostCall> stopped;
  for (int i = 0; i < 20; ++i) stopped.push_back({512, 3., kTimeBpm, false});
  auto s = runHostCalls(stopped, ratio);
  REQUIRE(s.stoppedBlocks == s.blocks);

  // playing with a playhead that does not move also reads stopped
  std::vector<HostCall> stuck;
  for (int i = 0; i < 20; ++i) stuck.push_back({512, 3., kTimeBpm, true});
  auto k = runHostCalls(stuck, ratio);
  REQUIRE(k.stoppedBlocks >= k.blocks - 8);
}

TEST_CASE("madronalib/core/audiocontext/beat_phasor_follows_a_locate", "[audiocontext]")
{
  // the playhead moves to another phase of the beat: the phasor is there within
  // the host's next buffer
  TestRandom rnd;
  auto calls = playSteadily(0., 48000, [&]() { return rnd(1, 512); });
  const int framesAfter = 4800;
  auto after = playSteadily(20.4, framesAfter, [&]() { return rnd(1, 512); });
  calls.insert(calls.end(), after.begin(), after.end());
  auto r = runHostCalls(calls, 1.f);

  // the frames processed after the locate, less the last block's last sample
  const int totalFrames = 48000 + framesAfter;
  const int framesIn = r.blocks * kFramesPerBlock - 48000 - 1;
  REQUIRE(framesIn > 0);
  REQUIRE(totalFrames - r.blocks * kFramesPerBlock < kFramesPerBlock);
  const double endPosition = 20.4 + framesIn * kTimeBpm / (60. * kTimeSr);
  REQUIRE(phaseDistance(r.lastBeatPhase, static_cast<float>(fmod(endPosition, 1.))) < 0.002f);
}

TEST_CASE("madronalib/core/audiocontext/beat_phasor_tempo", "[audiocontext]")
{
  const float ratio = 4.f;

  // a host that gives no tempo: the rate is measured from its positions
  {
    TestRandom rnd;
    auto calls = playSteadily(0., kTestFrames, [&]() { return rnd(1, 512); });
    for (auto& c : calls) c.bpm = 0.;
    auto r = runHostCalls(calls, ratio);
    REQUIRE(r.stoppedBlocks == 0);
    REQUIRE(r.beatCycles == Approx(kTestBeats).epsilon(0.01));
    REQUIRE(r.lockCycles == Approx(kTestBeats * ratio).epsilon(0.02));
  }

  // a host whose tempo is 2% off the rate its position moves at: the position wins
  {
    TestRandom rnd;
    auto calls = playSteadily(0., kTestFrames, [&]() { return rnd(1, 512); });
    for (auto& c : calls) c.bpm = kTimeBpm * 1.02;
    auto r = runHostCalls(calls, ratio);
    REQUIRE(r.backwardSteps == 0);
    REQUIRE(r.beatCycles == Approx(kTestBeats).epsilon(0.01));
    REQUIRE(r.lockCycles == Approx(kTestBeats * ratio).epsilon(0.01));
  }

  // a tempo that changes while playing
  {
    TestRandom rnd;
    std::vector<HostCall> calls;
    double position = 0.;
    for (int done = 0; done < kTestFrames;)
    {
      const int frames = rnd(1, 512);
      const double bpm = 90. + 60. * done / kTestFrames;
      calls.push_back({frames, position, bpm, true});
      position += frames * bpm / (60. * kTimeSr);
      done += frames;
    }
    auto r = runHostCalls(calls, ratio);
    REQUIRE(r.backwardSteps == 0);
    REQUIRE(r.stoppedBlocks == 0);
    REQUIRE(r.beatCycles == Approx(position).epsilon(0.01));
    REQUIRE(r.lockCycles == Approx(position * ratio).epsilon(0.01));
  }
}

// ================================================================
//  the beat phasor under a host like FL Studio
// ================================================================

namespace
{
// Process calls like those FL Studio 20 makes, from a recording of it running a
// VST3 at 44100 Hz. It cuts time at every 512 frames, its audio buffer, and also
// at every 212 frames, so a buffer arrives in two or three pieces of any size:
// 212 212 88, 124 212 176, 36 212 212 52 and so on. The position it gives each
// piece is exact. It also cuts at the end of a loop, where the position goes back
// to the start. Its first call after play is pressed still has the stopped position.
std::vector<HostCall> flStudioCalls(double bpm, double sr, double loopBeats, int loops)
{
  constexpr int kBufferFrames{512};
  constexpr int kPieceFrames{212};
  const double beatsPerFrame = bpm / (60. * sr);
  const int loopFrames = static_cast<int>(loopBeats / beatsPerFrame);

  std::vector<HostCall> calls;

  // stopped at the start of the loop
  for (int i = 0; i < 10; ++i) calls.push_back({kPieceFrames, 0., bpm, false});

  // t counts all frames since play was pressed and sets the cuts
  int t = 0;
  for (int loop = 0; loop < loops; ++loop)
  {
    for (int inLoop = 0; inLoop < loopFrames;)
    {
      const int toBuffer = kBufferFrames - (t % kBufferFrames);
      const int toPiece = kPieceFrames - (t % kPieceFrames);
      const int frames = std::min({toBuffer, toPiece, loopFrames - inLoop});
      calls.push_back({frames, inLoop * beatsPerFrame, bpm, true});
      inLoop += frames;
      t += frames;
    }
  }

  // stopped where it ended
  for (int i = 0; i < 10; ++i) calls.push_back({kPieceFrames, 0., bpm, false});
  return calls;
}
}  // namespace

TEST_CASE("madronalib/core/audiocontext/beat_phasor_fl_studio", "[audiocontext]")
{
  // four passes of a one-bar loop at 130 bpm
  const double sr = 44100.;
  const double bpm = 130.;
  auto calls = flStudioCalls(bpm, sr, 4., 4);

  // the pieces are of many sizes, a good part of them shorter than a block
  int shortCalls{0};
  for (const auto& c : calls)
  {
    if (c.frames < static_cast<int>(kFramesPerBlock)) shortCalls++;
  }
  REQUIRE(shortCalls > static_cast<int>(calls.size()) / 10);

  // the beats the host played: its frames while its playhead moved, at its tempo
  double beats{0};
  int playingFrames{0};
  for (const auto& c : calls)
  {
    if (!c.playing) continue;
    playingFrames += c.frames;
    beats += c.frames * c.bpm / (60. * sr);
  }
  REQUIRE(beats == Approx(16.).margin(0.01));

  for (float ratio : {1.f, 4.f})
  {
    auto r = runHostCalls(calls, ratio, sr);
    INFO("ratio " << ratio << ", lock cycles " << r.lockCycles << ", beat cycles "
                  << r.beatCycles << ", backward steps " << r.backwardSteps);

    // the loop is a whole number of beats, so the phasor runs through it
    REQUIRE(r.backwardSteps == 0);
    REQUIRE(r.beatCycles == Approx(beats).epsilon(0.01));
    REQUIRE(r.lockCycles == Approx(beats * ratio).epsilon(0.01));

    // it runs only while the host plays. The first piece after play is pressed
    // has the stopped position, and reads stopped.
    REQUIRE(r.blocks - r.stoppedBlocks == Approx(playingFrames / kFramesPerBlock).margin(5));
  }
}
