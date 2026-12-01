//
// Created by Randy Jones on 2/27/25.
//


#include "MLAudioContext.h"

namespace ml
{

// AudioContext::ProcessTime

// Set the time and bpm. The time refers to the start of the current processing block.
// In a plugin, this should be called before each processing block with the latest info from the
// host. In an app, this can be called only when there are time / rate changes.

void AudioContext::ProcessTime::setTimeAndRate(const double ppqPos, const double bpmIn,
                                               bool isPlaying, size_t pendingSamples)
{
  // working around a bug I can't reproduce, so I'm covering all the bases.
  if (((ml::isNaN(ppqPos)) || (ml::isInfinite(ppqPos))) ||
      ((ml::isNaN(bpmIn)) || (ml::isInfinite(bpmIn))))
  {
    // debug << "PluginProcessor::ProcessTime::setTimeAndRate: bad input! \n";
    return;
  }

  // how far the host has run since the last call. A caller using ProcessTime
  // without an AudioContext reports no host frames, so count its blocks.
  const size_t elapsed = (hostFramesSincePreviousTime_ > 0) ? hostFramesSincePreviousTime_
                                                           : samplesSincePreviousTime_;

  // A call that repeats the last position when no time has passed, as a call of
  // no frames does, is not a stop and has nothing new to say.
  if ((elapsed == 0) && (ppqPos == ppqPos1_) && (isPlaying == playing1_))
  {
    bpm = bpmIn;
    return;
  }

  bpm = bpmIn;
  bool active = (ppqPos1_ != ppqPos) && isPlaying;
  bool justStarted = isPlaying && !playing1_;

  if (active)
  {
    // The rate comes from the host's tempo. Measuring it from the positions of
    // successive calls is a fallback for a host that gives no tempo.
    double rate = ((bpm > 0.) && (sampleRate > 0.)) ? bpm / (60. * sampleRate) : 0.;
    if ((rate <= 0.) && active1_ && (elapsed > 0) && (ppqPos > ppqPos1_))
    {
      rate = ml::clamp((ppqPos - ppqPos1_) / static_cast<double>(elapsed), 0., 1.);
    }

    // The host's position is for the first frame of its buffer. Any frames still
    // waiting to be processed come before that, and the next block starts with them.
    const double blockStartPos = ppqPos - static_cast<double>(pendingSamples) * rate;
    const double hostPhase =
        (blockStartPos > 0.) ? blockStartPos - floor(blockStartPos) : blockStartPos;

    if (justStarted)
    {
      // just start at 0 and don't attempt to match the playhead position.
      // this works well when we start at any 1/4 note.
      // there is still some weirdness when we try to lock onto other 16ths.
      samplesSinceStart = 0;
      omega_ = 0.;
      dpdt_ = rate;
      correctionSamplesLeft_ = 0;
    }
    else if (!active1_)
    {
      omega_ = hostPhase;
      dpdt_ = rate;
      correctionSamplesLeft_ = 0;
    }
    else
    {
      // We are running, so the phasor is already where it expects the host to be.
      // The phasor does not take the host's phase directly. Hosts cut time into
      // buffers of any size, and a phasor set anew for each one moves unevenly and
      // can step backwards, which reads as a wrap to anything following it.
      // Instead it keeps running, and its rate is adjusted to close what error
      // there is. It jumps only when the host's position does.
      double error = hostPhase - static_cast<double>(omega_);
      error -= round(error);

      constexpr double kJumpDistance{0.05};
      if (fabs(error) > kJumpDistance)
      {
        omega_ = hostPhase;
        dpdt_ = rate;
        correctionSamplesLeft_ = 0;
      }
      else
      {
        // close the error over a time longer than the host's buffers, so the
        // correction can't overshoot before the next call
        constexpr double kMinCorrectionSamples{2048.};
        const double correctionSamples = std::max(kMinCorrectionSamples, 2. * elapsed);
        dpdt_ = ml::clamp(rate + error / correctionSamples, rate * 0.5, rate * 2.);
        correctionSamplesLeft_ = static_cast<int64_t>(correctionSamples);
      }
    }
    rate_ = rate;

    // the unwrapped position starts each block where the playhead is
    nextPosition_ = blockStartPos;
  }
  else
  {
    omega_ = -1.;
    dpdt_ = 0.;
    rate_ = 0.;
    correctionSamplesLeft_ = 0;
    nextPosition_ = ppqPos;
  }

  running = active;

  ppqPos1_ = ppqPos;
  active1_ = active;
  playing1_ = isPlaying;
  samplesSincePreviousTime_ = 0;
  hostFramesSincePreviousTime_ = 0;
}

void AudioContext::ProcessTime::clear(void)
{
  dpdt_ = 0.;
  active1_ = false;
  playing1_ = false;
  running = false;
  quarterNotesPerSample = 0.;
  rate_ = 0.;
  correctionSamplesLeft_ = 0;
  samplesSincePreviousTime_ = 0;
  hostFramesSincePreviousTime_ = 0;
}

// generate phasors from the input parameters
void AudioContext::ProcessTime::makeTimeSignals()
{
  for (int n = 0; n < kFramesPerBlock; ++n)
  {
    quarterNotesPhase_[n] = omega_;
    omega_ += dpdt_;
    if (omega_ > 1.f)
    {
      omega_ -= 1.f;
    }
  }
  // a correction to the rate lasts until the error is closed, however long it
  // is until the next call
  if (correctionSamplesLeft_ > 0)
  {
    correctionSamplesLeft_ -= kFramesPerBlock;
    if (correctionSamplesLeft_ <= 0) dpdt_ = rate_;
  }

  // the unwrapped position moves at the host's tempo
  quarterNotesPosition = nextPosition_;
  quarterNotesPerSample = (running && (sampleRate > 0.)) ? bpm / (60. * sampleRate) : 0.;
  nextPosition_ += quarterNotesPerSample * kFramesPerBlock;

  samplesSincePreviousTime_ += kFramesPerBlock;
  samplesSinceStart += kFramesPerBlock;
}


// AudioContext

AudioContext::AudioContext(size_t nInputs, size_t nOutputs, size_t nEventChannels)
    : inputs(nInputs), outputs(nOutputs)
{
  resizeBuffers(nInputs, nOutputs, kMaxIOFramesDefault, nEventChannels);
  clear();
}

void AudioContext::setSampleRate(double r)
{
  currentTime.sampleRate = r;
  for (auto& ev : eventsToSignals_)
  {
    ev.setSampleRate(r);
  }
}

void AudioContext::resizeBuffers(size_t nInputs, size_t nOutputs, size_t maxFrames, size_t nEventChannels)
{
  maxFramesPerBlock_ = maxFrames;

  inputBuffers_.resize(nInputs);
  for (int i = 0; i < nInputs; ++i)
  {
    inputBuffers_[i].resize((int)maxFrames);
  }
  
  outputBuffers_.resize(nOutputs);
  for (int i = 0; i < nOutputs; ++i)
  {
    outputBuffers_[i].resize((int)maxFrames);
  }
  
  eventsToSignals_.resize(nEventChannels);

  postedEvents_.clear();
  for (size_t i = 0; i < nEventChannels; ++i)
  {
    postedEvents_.push_back(std::make_unique< Queue< Event > >(kPostedEventQueueSize));
  }
}

void AudioContext::updateTime(const double ppqPos, const double bpmIn, bool isPlaying)
{
  // the position is for the first frame of the host's next buffer, which follows
  // any frames still waiting for a whole block
  currentTime.setTimeAndRate(ppqPos, bpmIn, isPlaying, inputSamplesAccumulated_);
}

void AudioContext::clear()
{
  currentTime.clear();
  for (auto& ev : eventsToSignals_)
  {
    ev.clear();
  }
  
  // add a block of zeros to output buffer. We have a constant one-block delay between input and output.
  SignalBlock emptyBlock(0.f);
  for (auto& buf : outputBuffers_)
  {
    buf.clear();
    buf.write(emptyBlock);
  }
  
  inputSamplesAccumulated_ = 0;
}

// Buffer the external context and provide an internal context for the process function.
// Then run the process function in the internal context as many times are necessary to
// generate externalFrames of output.
void AudioContext::process(const float** externalInputs, float** externalOutputs,
                                  int externalFrames,
                               std::function<void(AudioContext*)> processFn)
{
  size_t nInputs = inputBuffers_.size();
  size_t nOutputs = outputBuffers_.size();
  
  if (nOutputs < 1) return;
  if (!externalOutputs) return;
  if (externalFrames > (int)maxFramesPerBlock_) return;

  currentTime.addHostFrames(externalFrames);

  // events posted from other threads join the channels here, on this thread, so
  // the event buffers are only ever touched from the audio thread.
  drainPostedEvents();
  
  // write vectors from external inputs (if any) to inputBuffers
  for (int c = 0; c < nInputs; c++)
  {
    if(externalInputs[c])
    {
      inputBuffers_[c].write(externalInputs[c], externalFrames);
    }
  }
  
  inputSamplesAccumulated_ += externalFrames;
  while (inputSamplesAccumulated_ >= kFramesPerBlock)
  {
    // read one block from each input buffer
    for (int c = 0; c < nInputs; c++)
    {
      inputs[c] = inputBuffers_[c].read();
    }
    
    // generate one block of time / event / controller signals
    currentTime.makeTimeSignals();
    for (auto& ev : eventsToSignals_)
    {
      ev.makeSignalBlock();
    }
    
    // run the signal processing function
    if(processFn) processFn(this);
    
    // write one block to each output buffer
    for (int c = 0; c < nOutputs; c++)
    {
      outputBuffers_[c].write(outputs[c]);
    }
        
    // shift any remaining events in buffer forward and fix accum counter
    for (auto& ev : eventsToSignals_)
    {
      ev.adjustEventsInBuffer(kFramesPerBlock);
    }
    inputSamplesAccumulated_ -= kFramesPerBlock;
  }
  
  // read from outputBuffers to external outputs. A channel the host has no
  // buffer for is dropped, not left in its ring: otherwise the ring fills and,
  // when the host does supply the channel, it lags the others by the ring size.
  for(int c = 0; c < nOutputs; c++)
  {
    if (externalOutputs[c])
    {
      outputBuffers_[c].read(externalOutputs[c], externalFrames);
    }
    else
    {
      outputBuffers_[c].discard(externalFrames);
    }
  }
}

const EventsToSignals::Voice& AudioContext::getInputVoice(int n, int c) const
{
  return eventsToSignals_[c].getVoice(n);
}

SignalBlock AudioContext::getInputController(size_t ctrlNumber, int c) const
{
  SignalBlock r(0.f);
  if(c < eventsToSignals_.size())
  {
    r = eventsToSignals_[c].getController(ctrlNumber).output;
  }
  return r;
}

void AudioContext::addInputEvent(const Event& e, int chan)
{
  if ((e.type == kNoteOn) && noteOnFilter_ && noteOnFilter_(noteOnFilterContext_, e)) return;
  Event adjusted = e;
  adjusted.time += inputSamplesAccumulated_;
  eventsToSignals_[chan].addEvent(adjusted);
}

bool AudioContext::postInputEvent(const Event& e, int chan)
{
  if (chan < 0 || chan >= (int)postedEvents_.size()) return false;
  return postedEvents_[chan]->push(e);
}

// Move posted events into their channels. Their times are relative to the next
// block, so a posted event's time of 0 lands at frame 0 of the first block of
// this process() call, as addInputEvent() would place it.
void AudioContext::drainPostedEvents()
{
  for (size_t chan = 0; chan < postedEvents_.size(); ++chan)
  {
    Event e;
    while (postedEvents_[chan]->pop(e))
    {
      addInputEvent(e, (int)chan);
    }
  }
}

}  // namespace ml
