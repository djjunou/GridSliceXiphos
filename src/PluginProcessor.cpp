#include "PluginProcessor.h"
#include "PluginEditor.h"

//==============================================================================
GridSliceXiphosProcessor::GridSliceXiphosProcessor()
    : AudioProcessor (BusesProperties().withOutput ("Output", juce::AudioChannelSet::stereo(), true)),
      apvts (*this, nullptr, "PARAMS", createParameterLayout())
{
    formatManager.registerBasicFormats();
}

GridSliceXiphosProcessor::~GridSliceXiphosProcessor() = default;

//==============================================================================
juce::AudioProcessorValueTreeState::ParameterLayout GridSliceXiphosProcessor::createParameterLayout()
{
    using namespace juce;
    AudioProcessorValueTreeState::ParameterLayout layout;

    layout.add (std::make_unique<AudioParameterFloat> (
        ParameterID { pidBpm, 1 }, "BPM",
        NormalisableRange<float> (30.0f, 300.0f, 0.1f), 180.0f));

    layout.add (std::make_unique<AudioParameterBool> (
        ParameterID { pidSyncHost, 1 }, "Sync to Host BPM", false));

    layout.add (std::make_unique<AudioParameterChoice> (
        ParameterID { pidDivision, 1 }, "Division",
        StringArray { "1/1", "1/2", "1/4", "1/8", "1/8T", "1/16", "1/16T", "1/32", "1/64" },
        gridslice::divSixteenth));

    layout.add (std::make_unique<AudioParameterFloat> (
        ParameterID { pidOffsetMs, 1 }, "Offset (ms)",
        NormalisableRange<float> (0.0f, 2000.0f, 0.1f), 0.0f));

    layout.add (std::make_unique<AudioParameterInt> (
        ParameterID { pidRootNote, 1 }, "Root Note", 0, 84, 36));

    layout.add (std::make_unique<AudioParameterChoice> (
        ParameterID { pidPlayMode, 1 }, "Play Mode",
        StringArray { "One-Shot", "Gate" }, 0));

    layout.add (std::make_unique<AudioParameterFloat> (
        ParameterID { pidFadeMs, 1 }, "Fade (ms)",
        NormalisableRange<float> (0.0f, 20.0f, 0.1f), 2.0f));

    layout.add (std::make_unique<AudioParameterChoice> (
        ParameterID { pidFilterType, 1 }, "Filter",
        StringArray { "Off", "LowPass", "HighPass", "BandPass" }, 0));

    layout.add (std::make_unique<AudioParameterFloat> (
        ParameterID { pidCutoff, 1 }, "Cutoff (Hz)",
        NormalisableRange<float> (20.0f, 18000.0f, 1.0f, 0.3f), 18000.0f));

    layout.add (std::make_unique<AudioParameterFloat> (
        ParameterID { pidResonance, 1 }, "Resonance (Q)",
        NormalisableRange<float> (0.3f, 8.0f, 0.01f), 0.7f));

    layout.add (std::make_unique<AudioParameterFloat> (
        ParameterID { pidGainDb, 1 }, "Gain (dB)",
        NormalisableRange<float> (-24.0f, 12.0f, 0.1f), 0.0f));

    layout.add (std::make_unique<AudioParameterFloat> (
        ParameterID { pidImgOpacity, 1 }, "GUI Image Opacity",
        NormalisableRange<float> (0.0f, 1.0f, 0.01f), 0.35f));

    // Bundled skins are embedded in the binary (BinaryData). Index 3 = none.
    // (v1.1: custom-PNG picker removed. Beta 1: skins replaced with the
    // user's own chrome-logo artworks, old sword skins removed.)
    layout.add (std::make_unique<AudioParameterChoice> (
        ParameterID { pidSkin, 1 }, "Skin",
        StringArray { "Chrome Bloom (Default)", "Chrome Sky",
                      "Iridescent", "None" },
        0));

    // ADSR envelope (v1.3). Attack/Release of 0 ms fall back to the Fade
    // time, which reproduces the pre-ADSR behaviour at default settings.
    layout.add (std::make_unique<AudioParameterFloat> (
        ParameterID { pidAttack, 1 }, "Attack (ms)",
        NormalisableRange<float> (0.0f, 2000.0f, 0.1f), 0.0f));
    layout.add (std::make_unique<AudioParameterFloat> (
        ParameterID { pidDecay, 1 }, "Decay (ms)",
        NormalisableRange<float> (0.0f, 2000.0f, 0.1f), 0.0f));
    layout.add (std::make_unique<AudioParameterFloat> (
        ParameterID { pidSustain, 1 }, "Sustain (%)",
        NormalisableRange<float> (0.0f, 100.0f, 0.1f), 100.0f));
    layout.add (std::make_unique<AudioParameterFloat> (
        ParameterID { pidRelease, 1 }, "Release (ms)",
        NormalisableRange<float> (0.0f, 2000.0f, 0.1f), 0.0f));

    // Colour-vision friendly UI palettes: Normal / Protan (P) /
    // Deutan (D) / Tritan (T).
    layout.add (std::make_unique<AudioParameterChoice> (
        ParameterID { pidUiColor, 1 }, "Colour Vision",
        StringArray { "Normal", "P-type (Protan)", "D-type (Deutan)",
                      "T-type (Tritan)" },
        0));

    // Skin image aspect handling.
    layout.add (std::make_unique<AudioParameterChoice> (
        ParameterID { pidBgAspect, 1 }, "BG Aspect",
        StringArray { "Native", "4:3 to 16:9", "16:10 to 16:9" }, 1));

    layout.add (std::make_unique<AudioParameterChoice> (
        ParameterID { pidSensitivity, 1 }, "Drag Sensitivity",
        StringArray { "Low", "Normal", "High", "Very High" }, 1));

    // Master chain (v1.4): 3-band EQ with Digital / N / ISO modes.
    layout.add (std::make_unique<AudioParameterChoice> (
        ParameterID { pidEqMode, 1 }, "EQ Mode",
        StringArray { "Digital", "N (Neve)", "ISO" }, 0));
    layout.add (std::make_unique<AudioParameterFloat> (
        ParameterID { pidEqLowGain, 1 }, "EQ Low Gain (dB)",
        NormalisableRange<float> (-15.0f, 15.0f, 0.1f), 0.0f));
    layout.add (std::make_unique<AudioParameterFloat> (
        ParameterID { pidEqMidGain, 1 }, "EQ Mid Gain (dB)",
        NormalisableRange<float> (-15.0f, 15.0f, 0.1f), 0.0f));
    layout.add (std::make_unique<AudioParameterFloat> (
        ParameterID { pidEqHighGain, 1 }, "EQ High Gain (dB)",
        NormalisableRange<float> (-15.0f, 15.0f, 0.1f), 0.0f));
    layout.add (std::make_unique<AudioParameterFloat> (
        ParameterID { pidEqLowFreq, 1 }, "EQ Low Freq (Hz)",
        NormalisableRange<float> (40.0f, 400.0f, 1.0f, 0.4f), 100.0f));
    layout.add (std::make_unique<AudioParameterFloat> (
        ParameterID { pidEqMidFreq, 1 }, "EQ Mid Freq (Hz)",
        NormalisableRange<float> (200.0f, 8000.0f, 1.0f, 0.4f), 1000.0f));
    layout.add (std::make_unique<AudioParameterFloat> (
        ParameterID { pidEqHighFreq, 1 }, "EQ High Freq (Hz)",
        NormalisableRange<float> (2000.0f, 16000.0f, 1.0f, 0.4f), 8000.0f));
    // ISO band levels: -50 dB acts as full kill.
    layout.add (std::make_unique<AudioParameterFloat> (
        ParameterID { pidIsoLow, 1 }, "ISO Low (dB)",
        NormalisableRange<float> (-50.0f, 6.0f, 0.1f), 0.0f));
    layout.add (std::make_unique<AudioParameterFloat> (
        ParameterID { pidIsoMid, 1 }, "ISO Mid (dB)",
        NormalisableRange<float> (-50.0f, 6.0f, 0.1f), 0.0f));
    layout.add (std::make_unique<AudioParameterFloat> (
        ParameterID { pidIsoHigh, 1 }, "ISO High (dB)",
        NormalisableRange<float> (-50.0f, 6.0f, 0.1f), 0.0f));

    // Built-in reverb (monitor chain only; exports stay dry).
    layout.add (std::make_unique<AudioParameterFloat> (
        ParameterID { pidRevMix, 1 }, "Reverb Mix (%)",
        NormalisableRange<float> (0.0f, 100.0f, 0.1f), 0.0f));
    layout.add (std::make_unique<AudioParameterFloat> (
        ParameterID { pidRevSize, 1 }, "Reverb Size (%)",
        NormalisableRange<float> (0.0f, 100.0f, 0.1f), 50.0f));
    layout.add (std::make_unique<AudioParameterFloat> (
        ParameterID { pidRevDamp, 1 }, "Reverb Damping (%)",
        NormalisableRange<float> (0.0f, 100.0f, 0.1f), 50.0f));
    layout.add (std::make_unique<AudioParameterFloat> (
        ParameterID { pidRevWidth, 1 }, "Reverb Width (%)",
        NormalisableRange<float> (0.0f, 100.0f, 0.1f), 100.0f));

    // Soft clipper at the very end of the monitor chain.
    layout.add (std::make_unique<AudioParameterFloat> (
        ParameterID { pidClipCeil, 1 }, "Clip Ceiling (dB)",
        NormalisableRange<float> (-6.0f, 0.0f, 0.1f), 0.0f));
    layout.add (std::make_unique<AudioParameterFloat> (
        ParameterID { pidClipAmt, 1 }, "Clip Amount (%)",
        NormalisableRange<float> (0.0f, 100.0f, 0.1f), 0.0f));

    return layout;
}

//==============================================================================
void GridSliceXiphosProcessor::prepareToPlay (double sampleRate, int samplesPerBlock)
{
    currentHostSampleRate = sampleRate;
    juce::dsp::ProcessSpec spec { sampleRate, (juce::uint32) samplesPerBlock, 1 };
    filterL.prepare (spec);
    filterR.prepare (spec);
    filterL.reset();
    filterR.reset();
    for (auto& v : voices)
        v.active = false;

    // Master chain
    juce::dsp::ProcessSpec spec2 { sampleRate, (juce::uint32) samplesPerBlock, 2 };
    for (int ch = 0; ch < 2; ++ch)
    {
        eqLow[(size_t) ch].prepare (spec);
        eqMid[(size_t) ch].prepare (spec);
        eqHigh[(size_t) ch].prepare (spec);
        isoLpA[(size_t) ch].prepare (spec);
        isoLpB[(size_t) ch].prepare (spec);
        isoHpA[(size_t) ch].prepare (spec);
        isoHpB[(size_t) ch].prepare (spec);
        isoMidLpA[(size_t) ch].prepare (spec);
        isoMidLpB[(size_t) ch].prepare (spec);
        isoMidHpA[(size_t) ch].prepare (spec);
        isoMidHpB[(size_t) ch].prepare (spec);
        kShelf[(size_t) ch].prepare (spec);
        kHp[(size_t) ch].prepare (spec);

        // BS.1770 K-weighting: stage 1 shelf + stage 2 high-pass.
        kShelf[(size_t) ch].coefficients =
            juce::dsp::IIR::Coefficients<float>::makeHighShelf (
                sampleRate, 1681.974450955533, 0.7071752369554196,
                juce::Decibels::decibelsToGain (3.999843853973347));
        kHp[(size_t) ch].coefficients =
            juce::dsp::IIR::Coefficients<float>::makeHighPass (
                sampleRate, 38.13547087602444, 0.5003270373238773);

        // ISO crossovers: Linkwitz-Riley 4th order = two cascaded
        // Butterworth sections (Q = 0.7071) at 250 Hz / 4 kHz. The mid
        // band is HP250(LP4k(x)) with the same sections, so each band
        // can be killed independently (a subtractive mid would leave a
        // phase residual that defeats the low/high kills).
        auto lp250 = juce::dsp::IIR::Coefficients<float>::makeLowPass (sampleRate, 250.0, 0.70710678);
        auto hp4k  = juce::dsp::IIR::Coefficients<float>::makeHighPass (sampleRate, 4000.0, 0.70710678);
        auto lp4k  = juce::dsp::IIR::Coefficients<float>::makeLowPass (sampleRate, 4000.0, 0.70710678);
        auto hp250 = juce::dsp::IIR::Coefficients<float>::makeHighPass (sampleRate, 250.0, 0.70710678);
        isoLpA[(size_t) ch].coefficients = lp250;
        isoLpB[(size_t) ch].coefficients = lp250;
        isoHpA[(size_t) ch].coefficients = hp4k;
        isoHpB[(size_t) ch].coefficients = hp4k;
        isoMidLpA[(size_t) ch].coefficients = lp4k;
        isoMidLpB[(size_t) ch].coefficients = lp4k;
        isoMidHpA[(size_t) ch].coefficients = hp250;
        isoMidHpB[(size_t) ch].coefficients = hp250;
    }
    reverb.prepare (spec2);
    reverb.reset();
    lastEqMode = -1; // force EQ coefficient recompute
    isoLowBuf.setSize (2, samplesPerBlock);
    isoMidBuf.setSize (2, samplesPerBlock);
    isoHighBuf.setSize (2, samplesPerBlock);
    for (auto& s : statRing)
        s = {};
    statHead = 0;
    lufsPendingSq = 0.0;
    lufsPendingN = 0;
    lufsM.store (-70.0f);
    lufsS.store (-70.0f);
    peakDb.store (-70.0f);
}

void GridSliceXiphosProcessor::releaseResources() {}

bool GridSliceXiphosProcessor::isBusesLayoutSupported (const BusesLayout& layouts) const
{
    return layouts.getMainOutputChannelSet() == juce::AudioChannelSet::stereo()
        || layouts.getMainOutputChannelSet() == juce::AudioChannelSet::mono();
}

//==============================================================================
// Sample loading / grid maths (message thread, except where noted)

bool GridSliceXiphosProcessor::loadSample (const juce::File& file)
{
    std::unique_ptr<juce::AudioFormatReader> reader (
        formatManager.createReaderFor (file));
    if (reader == nullptr || reader->lengthInSamples <= 0)
        return false;

    auto loaded = std::make_shared<LoadedSample>();
    loaded->buffer.setSize ((int) reader->numChannels, (int) reader->lengthInSamples);
    reader->read (&loaded->buffer, 0, (int) reader->lengthInSamples, 0, true, true);

    // Sanitise non-finite samples: a NaN/Inf in a float WAV would
    // otherwise poison every IIR state downstream permanently.
    for (int ch = 0; ch < loaded->buffer.getNumChannels(); ++ch)
    {
        auto* data = loaded->buffer.getWritePointer (ch);
        for (int i = 0; i < loaded->buffer.getNumSamples(); ++i)
            if (! std::isfinite (data[i]))
                data[i] = 0.0f;
    }
    loaded->sampleRate = reader->sampleRate;
    loaded->name = file.getFileName();
    loaded->file = file;

    std::atomic_store_explicit (&sample, std::shared_ptr<const LoadedSample> (loaded),
                                std::memory_order_release);
    sampleVersion.fetch_add (1);
    return true;
}

double GridSliceXiphosProcessor::effectiveBpm() const
{
    if (paramFloat (pidSyncHost) > 0.5f)
    {
        const double h = hostBpm.load();
        if (h > 20.0 && h < 400.0)
            return h;
    }
    return paramFloat (pidBpm);
}

double GridSliceXiphosProcessor::currentSliceLengthSamples() const
{
    auto snap = currentSample();
    if (snap == nullptr)
        return 0.0;
    return gridslice::samplesPerSlice (snap->sampleRate, effectiveBpm(),
                                       (int) paramFloat (pidDivision));
}

int GridSliceXiphosProcessor::currentNumSlices() const
{
    auto snap = currentSample();
    if (snap == nullptr)
        return 0;
    const double len = currentSliceLengthSamples();
    const long long offset = (long long) std::llround (
        paramFloat (pidOffsetMs) * 0.001 * snap->sampleRate);
    return gridslice::numSlices (snap->buffer.getNumSamples(), offset, len);
}

long long GridSliceXiphosProcessor::sliceStartSamples (int index) const
{
    auto snap = currentSample();
    if (snap == nullptr)
        return 0;
    const long long offset = (long long) std::llround (
        paramFloat (pidOffsetMs) * 0.001 * snap->sampleRate);
    return gridslice::sliceStart (index, offset, currentSliceLengthSamples());
}

long long GridSliceXiphosProcessor::sliceEndSamples (int index) const
{
    auto snap = currentSample();
    if (snap == nullptr)
        return 0;
    const long long offset = (long long) std::llround (
        paramFloat (pidOffsetMs) * 0.001 * snap->sampleRate);
    return gridslice::sliceEnd (index, offset, currentSliceLengthSamples(),
                                snap->buffer.getNumSamples());
}

//==============================================================================
// Voices (audio thread)

void GridSliceXiphosProcessor::startVoice (int sliceIndex, int midiNote, float velocity,
                                      std::shared_ptr<const LoadedSample>& snap)
{
    if (snap == nullptr || sliceIndex < 0 || sliceIndex >= currentNumSlices())
        return;

    Voice* target = nullptr;
    juce::uint64 oldestOrder = std::numeric_limits<juce::uint64>::max();
    for (auto& v : voices)
    {
        if (! v.active) { target = &v; break; }
        if (v.startOrder < oldestOrder) { oldestOrder = v.startOrder; target = &v; }
    }
    // (target is the oldest voice when all 32 are busy)

    target->active = true;
    target->releasing = false;
    target->sliceIndex = sliceIndex;
    target->midiNote = midiNote;
    target->pos = (double) sliceStartSamples (sliceIndex);
    target->endPos = (double) sliceEndSamples (sliceIndex);
    target->velocity = velocity;
    target->env = 0.0;
    target->envStage = 0;
    target->startOrder = ++voiceCounter;
    playingSlice.store (sliceIndex);
}

void GridSliceXiphosProcessor::renderVoices (juce::AudioBuffer<float>& buffer,
                                        std::shared_ptr<const LoadedSample>& snap)
{
    const int numOut = buffer.getNumSamples();
    const int outChans = buffer.getNumChannels();
    if (snap == nullptr)
        return;

    const auto& src = snap->buffer;
    const int srcChans = src.getNumChannels();
    const double ratio = snap->sampleRate / currentHostSampleRate; // file samples per host sample

    // ADSR times in host samples. Attack/Release of 0 fall back to the
    // Fade time (the pre-ADSR de-click behaviour).
    const auto msToSamples = [this] (float ms)
    {
        return juce::jmax (1.0, (double) ms * 0.001 * currentHostSampleRate);
    };
    const double fadeS  = msToSamples (paramFloat (pidFadeMs));
    const double atkS   = paramFloat (pidAttack)  <= 0.0f ? fadeS : msToSamples (paramFloat (pidAttack));
    const double decS   = msToSamples (paramFloat (pidDecay));
    const double relS   = paramFloat (pidRelease) <= 0.0f ? fadeS : msToSamples (paramFloat (pidRelease));
    const double susLvl = juce::jlimit (0.0, 1.0, (double) paramFloat (pidSustain) * 0.01);

    bool anyActive = false;

    for (auto& v : voices)
    {
        if (! v.active)
            continue;
        anyActive = true;

        for (int i = 0; i < numOut; ++i)
        {
            if (! v.active)
                break;

            // ADSR envelope. Release starts on note-off (gate mode) or
            // when the remaining slice is shorter than the release time,
            // so the tail stays audible inside the slice. The end-of-
            // slice release must not pre-empt the attack: with a release
            // longer than the slice it would otherwise swallow the whole
            // slice (envelope stuck at 0 in stage 3).
            const double remainHost = (v.endPos - v.pos) / ratio;
            if (v.releasing || (remainHost <= relS && v.envStage >= 1))
                v.envStage = 3;

            switch (v.envStage)
            {
                case 0: // attack
                    v.env = juce::jmin (1.0, v.env + 1.0 / atkS);
                    if (v.env >= 1.0)
                        v.envStage = 1;
                    break;
                case 1: // decay down to the sustain level
                    v.env = juce::jmax (susLvl, v.env - (1.0 - susLvl) / decS);
                    if (v.env <= susLvl + 1.0e-9)
                        v.envStage = 2;
                    break;
                case 2: // sustain
                    v.env = susLvl;
                    break;
                default: // release
                    v.env = juce::jmax (0.0, v.env - 1.0 / relS);
                    break;
            }

            if (v.envStage == 3 && v.env <= 0.0)
            {
                v.active = false;
                break;
            }
            if (v.pos >= v.endPos)
            {
                // Silent tail: never read past the slice end (no bleed
                // into the next slice); just let the envelope finish.
                v.envStage = 3;
                if (v.env <= 0.0)
                    v.active = false;
                continue;
            }

            // Linear-interpolated read, file samples -> stereo out.
            const long long idx = (long long) v.pos;
            const float frac = (float) (v.pos - (double) idx);
            const long long idx2 = std::min (idx + 1, (long long) src.getNumSamples() - 1);
            const float gain = (float) v.env * v.velocity;

            for (int ch = 0; ch < outChans; ++ch)
            {
                const int srcCh = juce::jmin (ch, srcChans - 1);
                const float s1 = src.getSample (srcCh, (int) idx);
                const float s2 = src.getSample (srcCh, (int) idx2);
                buffer.addSample (ch, i, (s1 + (s2 - s1) * frac) * gain);
            }
            v.pos += ratio;
        }
    }

    if (! anyActive)
        playingSlice.store (-1);
}

//==============================================================================
void GridSliceXiphosProcessor::processBlock (juce::AudioBuffer<float>& buffer,
                                        juce::MidiBuffer& midiMessages)
{
    juce::ScopedNoDenormals noDenormals;
    buffer.clear();

    auto snap = currentSample();

    // Host tempo (for optional sync + display)
    if (auto* ph = getPlayHead())
        if (auto pos = ph->getPosition())
            if (auto bpm = pos->getBpm())
                hostBpm.store (*bpm);

    // Filter settings
    const int fType = (int) paramFloat (pidFilterType);
    if (fType > 0)
    {
        using FT = juce::dsp::StateVariableTPTFilterType;
        const auto type = fType == 1 ? FT::lowpass : (fType == 2 ? FT::highpass : FT::bandpass);
        for (auto* f : { &filterL, &filterR })
        {
            f->setType (type);
            f->setCutoffFrequency (paramFloat (pidCutoff));
            f->setResonance (paramFloat (pidResonance));
        }
    }

    const int rootNote = (int) paramFloat (pidRootNote);
    const bool gateMode = paramFloat (pidPlayMode) > 0.5f;
    const int numSamples = buffer.getNumSamples();
    const int numChans = buffer.getNumChannels();

    // Render one segment [start, start+len) through voices + filter +
    // master chain. The block is split at MIDI event positions so
    // notes start/stop sample-accurately instead of being quantised
    // to the block start.
    auto renderSegment = [&] (int start, int len)
    {
        if (len <= 0)
            return;
        juce::AudioBuffer<float> seg (buffer.getArrayOfWritePointers(), numChans, start, len);

        renderVoices (seg, snap);

        if (fType > 0)
        {
            for (int i = 0; i < len; ++i)
            {
                seg.setSample (0, i, filterL.processSample (0, seg.getSample (0, i)));
                if (numChans > 1)
                    seg.setSample (1, i, filterR.processSample (0, seg.getSample (1, i)));
            }
        }

        // Master chain: EQ/ISO -> reverb -> gain -> clipper (monitor
        // only; slice export always stays dry).
        applyEqOrIso (seg);

        const float revMix = paramFloat (pidRevMix) * 0.01f;
        if (revMix > 0.001f)
        {
            juce::dsp::Reverb::Parameters rp;
            rp.roomSize = paramFloat (pidRevSize) * 0.01f;
            rp.damping = paramFloat (pidRevDamp) * 0.01f;
            rp.width = paramFloat (pidRevWidth) * 0.01f;
            rp.wetLevel = revMix;
            rp.dryLevel = 1.0f - revMix;
            rp.freezeMode = 0.0f;
            reverb.setParameters (rp);
            juce::dsp::AudioBlock<float> block (seg);
            juce::dsp::ProcessContextReplacing<float> ctx (block);
            reverb.process (ctx);
        }

        seg.applyGain (juce::Decibels::decibelsToGain (paramFloat (pidGainDb)));

        applyClipper (seg);
        measureLufs (seg);
    };

    // Audition request from the editor (waveform click): starts at 0.
    const int audition = auditionRequest.exchange (-1);
    if (audition >= 0 && snap != nullptr)
        startVoice (audition, rootNote + audition, 1.0f, snap);

    int currentPos = 0;
    for (const auto metadata : midiMessages)
    {
        const int pos = juce::jlimit (0, numSamples, metadata.samplePosition);
        if (pos > currentPos)
        {
            renderSegment (currentPos, pos - currentPos);
            currentPos = pos;
        }

        const auto msg = metadata.getMessage();
        if (msg.isNoteOn())
        {
            startVoice (msg.getNoteNumber() - rootNote, msg.getNoteNumber(),
                        msg.getFloatVelocity(), snap);
        }
        else if (msg.isNoteOff() && gateMode)
        {
            for (auto& v : voices)
                if (v.active && v.midiNote == msg.getNoteNumber())
                    v.releasing = true;
        }
        else if (msg.isAllNotesOff() || msg.isAllSoundOff())
        {
            for (auto& v : voices)
                v.releasing = true;
        }
    }
    renderSegment (currentPos, numSamples - currentPos);
}

//==============================================================================
// Master chain (audio thread)

void GridSliceXiphosProcessor::applyEqOrIso (juce::AudioBuffer<float>& buffer)
{
    const int mode = (int) paramFloat (pidEqMode);
    const int numCh = juce::jmin (2, buffer.getNumChannels());
    const int n = buffer.getNumSamples();
    const double sr = currentHostSampleRate;
    using Coeffs = juce::dsp::IIR::Coefficients<float>;

    if (mode == 2)
    {
        // ISO: 3-way Linkwitz-Riley isolator (250 Hz / 4 kHz). The mid
        // band is HP250(LP4k(x)) from the same LR sections, so each
        // band kills independently and the three bands sum flat in
        // magnitude at unity gains.
        if (isoLowBuf.getNumSamples() < n)
        {
            isoLowBuf.setSize (2, n, false, false, true);
            isoMidBuf.setSize (2, n, false, false, true);
            isoHighBuf.setSize (2, n, false, false, true);
        }
        auto levelGain = [] (float db)
        {
            return db <= -49.5f ? 0.0f : juce::Decibels::decibelsToGain (db);
        };
        const float lg = levelGain (paramFloat (pidIsoLow));
        const float mg = levelGain (paramFloat (pidIsoMid));
        const float hg = levelGain (paramFloat (pidIsoHigh));

        for (int ch = 0; ch < numCh; ++ch)
        {
            auto& lpA = isoLpA[(size_t) ch];
            auto& lpB = isoLpB[(size_t) ch];
            auto& hpA = isoHpA[(size_t) ch];
            auto& hpB = isoHpB[(size_t) ch];
            auto& mLpA = isoMidLpA[(size_t) ch];
            auto& mLpB = isoMidLpB[(size_t) ch];
            auto& mHpA = isoMidHpA[(size_t) ch];
            auto& mHpB = isoMidHpB[(size_t) ch];
            for (int i = 0; i < n; ++i)
            {
                const float x = buffer.getSample (ch, i);
                isoLowBuf.setSample (ch, i, lpB.processSample (lpA.processSample (x)));
                isoHighBuf.setSample (ch, i, hpB.processSample (hpA.processSample (x)));
                isoMidBuf.setSample (ch, i,
                                     mHpB.processSample (mHpA.processSample (
                                         mLpB.processSample (mLpA.processSample (x)))));
            }
        }
        for (int ch = 0; ch < numCh; ++ch)
            for (int i = 0; i < n; ++i)
                buffer.setSample (ch, i, isoLowBuf.getSample (ch, i) * lg
                                              + isoMidBuf.getSample (ch, i) * mg
                                              + isoHighBuf.getSample (ch, i) * hg);
        return;
    }

    const float gL = paramFloat (pidEqLowGain);
    const float gM = paramFloat (pidEqMidGain);
    const float gH = paramFloat (pidEqHighGain);
    const bool neve = (mode == 1);
    if (! neve && std::abs (gL) < 0.05f && std::abs (gM) < 0.05f && std::abs (gH) < 0.05f)
        return; // digital + flat = true bypass

    const double qShelf = neve ? 0.5 : 0.9;   // N mode: gentler shoulders
    const double qMid = neve ? 0.6 : 1.2;     // N mode: wider peak

    // Recompute coefficients only when a relevant parameter changed
    // (allocating coefficient objects every block is not realtime-safe).
    const float fL = paramFloat (pidEqLowFreq);
    const float fM = paramFloat (pidEqMidFreq);
    const float fH = paramFloat (pidEqHighFreq);
    if (mode != lastEqMode || ! juce::exactlyEqual (sr, lastEqSr)
        || ! juce::exactlyEqual (gL, lastEqGains[0]) || ! juce::exactlyEqual (gM, lastEqGains[1])
        || ! juce::exactlyEqual (gH, lastEqGains[2])
        || ! juce::exactlyEqual (fL, lastEqFreqs[0]) || ! juce::exactlyEqual (fM, lastEqFreqs[1])
        || ! juce::exactlyEqual (fH, lastEqFreqs[2]))
    {
        for (int ch = 0; ch < 2; ++ch)
        {
            eqLow[(size_t) ch].coefficients = Coeffs::makeLowShelf (
                sr, fL, qShelf, juce::Decibels::decibelsToGain (gL));
            eqMid[(size_t) ch].coefficients = Coeffs::makePeakFilter (
                sr, fM, qMid, juce::Decibels::decibelsToGain (gM));
            eqHigh[(size_t) ch].coefficients = Coeffs::makeHighShelf (
                sr, fH, qShelf, juce::Decibels::decibelsToGain (gH));
        }
        lastEqMode = mode;
        lastEqSr = sr;
        lastEqGains[0] = gL; lastEqGains[1] = gM; lastEqGains[2] = gH;
        lastEqFreqs[0] = fL; lastEqFreqs[1] = fM; lastEqFreqs[2] = fH;
    }

    for (int ch = 0; ch < numCh; ++ch)
    {
        for (int i = 0; i < n; ++i)
        {
            float s = buffer.getSample (ch, i);
            s = eqLow[(size_t) ch].processSample (s);
            s = eqMid[(size_t) ch].processSample (s);
            s = eqHigh[(size_t) ch].processSample (s);
            if (neve) // one gentle tanh saturation stage (lightweight N flavour)
                s = std::tanh (1.2f * s) * 1.1f;
            buffer.setSample (ch, i, s);
        }
    }
}

void GridSliceXiphosProcessor::applyClipper (juce::AudioBuffer<float>& buffer)
{
    const float amt = paramFloat (pidClipAmt) * 0.01f;
    if (amt <= 0.001f)
        return; // Amount 0 = off
    const float ceilLin = juce::Decibels::decibelsToGain (paramFloat (pidClipCeil));
    const float drive = 1.0f + amt * 5.0f;
    const float norm = ceilLin / std::tanh (drive);
    for (int ch = 0; ch < buffer.getNumChannels(); ++ch)
        for (int i = 0; i < buffer.getNumSamples(); ++i)
            buffer.setSample (ch, i, std::tanh (drive * buffer.getSample (ch, i)) * norm);
}

void GridSliceXiphosProcessor::measureLufs (juce::AudioBuffer<float>& buffer)
{
    const int numCh = juce::jmin (2, buffer.getNumChannels());
    const int n = buffer.getNumSamples();
    if (n <= 0)
        return;

    double sumSq = 0.0;
    float peak = 0.0f;
    for (int ch = 0; ch < numCh; ++ch)
        for (int i = 0; i < n; ++i)
        {
            const float raw = buffer.getSample (ch, i);
            peak = juce::jmax (peak, std::abs (raw));
            float s = kShelf[(size_t) ch].processSample (raw);
            s = kHp[(size_t) ch].processSample (s);
            sumSq += (double) s * (double) s;
        }

    // Aggregate into ~5ms hops before pushing to the ring, so the
    // 1024-entry ring always spans >5s (a per-block ring would cover
    // less than the 3s Short-term window at small block sizes).
    lufsPendingSq += sumSq;
    lufsPendingN += n;
    const int hopSamples = juce::jmax (1, (int) (currentHostSampleRate * 0.005));
    if (lufsPendingN >= hopSamples)
    {
        auto& st = statRing[(size_t) statHead];
        st.sumSq = lufsPendingSq;
        st.n = lufsPendingN;
        statHead = (statHead + 1) % (int) statRing.size();
        lufsPendingSq = 0.0;
        lufsPendingN = 0;
    }

    auto windowLufs = [this] (double seconds)
    {
        const double target = seconds * currentHostSampleRate;
        const int size = (int) statRing.size();
        double sq = 0.0, cnt = 0.0;
        for (int k = 0; k < size && cnt < target; ++k)
        {
            const auto& s = statRing[(size_t) (((statHead - 1 - k) % size + size) % size)];
            if (s.n <= 0)
                break;
            sq += s.sumSq;
            cnt += (double) s.n;
        }
        if (cnt <= 0.0)
            return -70.0;
        const double z = sq / cnt; // = meanSquare(L) + meanSquare(R)
        return z <= 1.0e-12 ? -70.0 : -0.691 + 10.0 * std::log10 (z);
    };

    lufsM.store ((float) windowLufs (0.4));
    lufsS.store ((float) windowLufs (3.0));
    const float newPeakDb = peak > 0.0f ? juce::Decibels::gainToDecibels (peak) : -70.0f;
    // Time-based peak decay (~25 dB/s), independent of block size.
    const float decayDb = 25.0f * (float) n / (float) currentHostSampleRate;
    peakDb.store (juce::jmax (newPeakDb, peakDb.load() - decayDb));
}

//==============================================================================
// Export (message thread)

int GridSliceXiphosProcessor::exportSlices (const juce::File& outputDir, juce::String& errorMessage)
{
    auto snap = currentSample();
    if (snap == nullptr)
    {
        errorMessage = "No sample loaded.";
        return 0;
    }

    const int count = currentNumSlices();
    if (count <= 0)
    {
        errorMessage = "No slices to export.";
        return 0;
    }

    if (! outputDir.createDirectory())
    {
        errorMessage = "Could not create output folder.";
        return 0;
    }
    auto bmsDir = outputDir.getChildFile ("bms");
    bmsDir.createDirectory();

    juce::WavAudioFormat wavFormat;
    const juce::String prefix = snap->file.getFileNameWithoutExtension();
    juce::String mapText;
    mapText << "# GridSliceXiphos export\n"
            << "# source: " << snap->name << "\n"
            << "# bpm: " << juce::String (effectiveBpm(), 2)
            << "  division: " << gridslice::divisionName ((int) paramFloat (pidDivision))
            << "  rootNote: " << (int) paramFloat (pidRootNote) << "\n\n";

    // BMS #WAV numbers are two base-36 digits: at most 1295 (ZZ)
    // slices can be represented. Beyond that, bms/ output is capped
    // (instead of silently overwriting ZZ.wav) and the map warns.
    constexpr int maxBmsSlices = 1295;
    int written = 0;
    int failed = 0;

    auto writeSliceFile = [&] (const juce::File& target, const juce::AudioBuffer<float>& slice, int len)
    {
        target.deleteFile();
        std::unique_ptr<juce::FileOutputStream> stream (target.createOutputStream());
        if (stream == nullptr)
            return false;
        std::unique_ptr<juce::AudioFormatWriter> writer (
            wavFormat.createWriterFor (stream.get(), snap->sampleRate,
                                       (unsigned int) slice.getNumChannels(),
                                       24, {}, 0));
        if (writer == nullptr)
            return false;
        stream.release(); // writer owns it now
        return writer->writeFromAudioSampleBuffer (slice, 0, len);
    };

    for (int i = 0; i < count; ++i)
    {
        const long long start = sliceStartSamples (i);
        const long long end = sliceEndSamples (i);
        const int len = (int) std::max<long long> (0, end - start);
        if (len <= 0)
            continue;

        juce::AudioBuffer<float> slice (snap->buffer.getNumChannels(), len);
        const int startInt = juce::jlimit (0, juce::jmax (0, snap->buffer.getNumSamples() - 1), (int) start);
        const int lenInt = juce::jlimit (0, snap->buffer.getNumSamples() - startInt, len);
        for (int ch = 0; ch < slice.getNumChannels(); ++ch)
            slice.copyFrom (ch, 0, snap->buffer, ch, startInt, lenInt);

        const juce::String decName = prefix + "_" + juce::String (i + 1).paddedLeft ('0', count >= 1000 ? 4 : 3) + ".wav";

        if (writeSliceFile (outputDir.getChildFile (decName), slice, len))
            ++written;
        else
            ++failed;

        if (i < maxBmsSlices)
        {
            const juce::String bmsName = gridslice::bmsNumber (i) + ".wav";
            if (! writeSliceFile (bmsDir.getChildFile (bmsName), slice, len))
                ++failed;
        }

        const double lenMs = 1000.0 * (double) len / snap->sampleRate;
        mapText << juce::String (i + 1).paddedLeft ('0', 3)
                << "  note " << ((int) paramFloat (pidRootNote) + i)
                << "  start " << (juce::int64) start
                << "  len " << juce::String (lenMs, 2) << " ms"
                << "  file " << decName << "\n";
    }

    mapText << "\n# BMS #WAV definitions (files in bms/ subfolder)\n";
    const int bmsCount = juce::jmin (count, maxBmsSlices);
    for (int i = 0; i < bmsCount; ++i)
        mapText << "#WAV" << gridslice::bmsNumber (i) << " "
                << gridslice::bmsNumber (i) << ".wav\n";
    if (count > maxBmsSlices)
        mapText << "# WARNING: " << count << " slices exceed the BMS #WAV limit of "
                << maxBmsSlices << " (ZZ); bms/ contains the first " << maxBmsSlices
                << " slices only. The numbered WAV export contains all slices.\n";

    if (! outputDir.getChildFile ("_map.txt").replaceWithText (mapText))
        ++failed;

    if (failed > 0)
        errorMessage = juce::String (failed) + " slice file(s) could not be written.";
    return written;
}

//==============================================================================
// State

void GridSliceXiphosProcessor::getStateInformation (juce::MemoryBlock& destData)
{
    auto state = apvts.copyState();
    if (auto snap = currentSample())
        state.setProperty ("samplePath", snap->file.getFullPathName(), nullptr);

    std::unique_ptr<juce::XmlElement> xml (state.createXml());
    copyXmlToBinary (*xml, destData);
}

void GridSliceXiphosProcessor::setStateInformation (const void* data, int sizeInBytes)
{
    std::unique_ptr<juce::XmlElement> xml (getXmlFromBinary (data, sizeInBytes));
    if (xml == nullptr)
        return;
    auto tree = juce::ValueTree::fromXml (*xml);
    if (! tree.isValid())
        return;
    apvts.replaceState (tree);
    const auto path = tree.getProperty ("samplePath", "").toString();
    if (path.isNotEmpty())
    {
        juce::File f (path);
        if (f.existsAsFile())
            loadSample (f);
    }
}

//==============================================================================
juce::AudioProcessorEditor* GridSliceXiphosProcessor::createEditor()
{
    return new GridSliceXiphosEditor (*this);
}

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return new GridSliceXiphosProcessor();
}
