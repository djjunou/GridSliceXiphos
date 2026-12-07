// test_processor.cpp — full functional test harness for GridSliceXiphos.
//
// Exercises the processor (slice math, MIDI playback, envelope, filter,
// master EQ/ISO/reverb/clipper/LUFS, export, state), the editor GUI
// (attachments, waveform audition, skins, palettes, EQ visibility,
// screenshots) and the built VST3 (hosted in-process), plus robustness
// fuzzing. Prints one PASS/FAIL line per check and exits non-zero on
// any failure.
//
// Usage: GridSliceXiphosFullTests [fixtureDir] [vst3Path] [outDir]
//   fixtureDir: dir with ffmpeg-generated format fixtures (mp3/ogg/...)
//   vst3Path:   path to the built GridSliceXiphos.vst3 bundle
//   outDir:     screenshots + plugin exports are written here

#include "../src/PluginProcessor.h"
#include "../src/PluginEditor.h"
#include "../src/SliceGrid.h"

#include <cmath>
#include <cstdio>
#include <random>
#include <vector>

#if JUCE_LINUX
 #include <X11/Xlib.h>
#endif

namespace
{

int gChecks = 0;
int gFailures = 0;
juce::String gSection;

void section (const char* name)
{
    gSection = name;
    std::printf ("\n== %s ==\n", name);
}

void check (bool cond, const char* what)
{
    ++gChecks;
    if (cond)
    {
        std::printf ("PASS [%s] %s\n", gSection.toRawUTF8(), what);
    }
    else
    {
        ++gFailures;
        std::printf ("FAIL [%s] %s\n", gSection.toRawUTF8(), what);
    }
}

void checkNear (double actual, double expected, double tol, const char* what)
{
    ++gChecks;
    if (std::abs (actual - expected) <= tol)
    {
        std::printf ("PASS [%s] %s (%.6g ~= %.6g)\n", gSection.toRawUTF8(), what, actual, expected);
    }
    else
    {
        ++gFailures;
        std::printf ("FAIL [%s] %s (got %.6g, expected %.6g +- %.3g)\n",
                     gSection.toRawUTF8(), what, actual, expected, tol);
    }
}

void checkRange (double actual, double lo, double hi, const char* what)
{
    ++gChecks;
    if (actual >= lo && actual <= hi)
    {
        std::printf ("PASS [%s] %s (%.6g in [%.3g, %.3g])\n", gSection.toRawUTF8(), what, actual, lo, hi);
    }
    else
    {
        ++gFailures;
        std::printf ("FAIL [%s] %s (got %.6g, expected in [%.3g, %.3g])\n",
                     gSection.toRawUTF8(), what, actual, lo, hi);
    }
}

using P = GridSliceXiphosProcessor;
constexpr double kPi = 3.14159265358979323846;

//==============================================================================
// Parameter / rendering helpers

void setParam (P& p, const char* id, float denormValue)
{
    if (auto* par = p.getApvts().getParameter (id))
        par->setValueNotifyingHost (par->convertTo0to1 (denormValue));
}

float getParam (P& p, const char* id)
{
    return p.getApvts().getRawParameterValue (id)->load();
}

struct MidiEventSpec
{
    int samplePos = 0;
    juce::MidiMessage msg;
};

MidiEventSpec noteOn (int pos, int note, float vel = 1.0f)
{
    return { pos, juce::MidiMessage::noteOn (1, note, vel) };
}
MidiEventSpec noteOff (int pos, int note)
{
    return { pos, juce::MidiMessage::noteOff (1, note) };
}
MidiEventSpec cc (int pos, int controller, int value)
{
    return { pos, juce::MidiMessage::controllerEvent (1, controller, value) };
}

// Renders `numSamples` through the processor in blocks, returning the
// collected output. Events are placed at absolute sample positions.
juce::AudioBuffer<float> render (P& p, int numSamples,
                                 const std::vector<MidiEventSpec>& events = {},
                                 int blockSize = 512, int outChans = 2)
{
    juce::AudioBuffer<float> out (outChans, numSamples);
    out.clear();
    juce::AudioBuffer<float> block (outChans, blockSize);
    for (int start = 0; start < numSamples; start += blockSize)
    {
        const int n = juce::jmin (blockSize, numSamples - start);
        block.setSize (outChans, n, false, false, true);
        block.clear();
        juce::MidiBuffer midi;
        for (auto& e : events)
            if (e.samplePos >= start && e.samplePos < start + n)
                midi.addEvent (e.msg, e.samplePos - start);
        p.processBlock (block, midi);
        for (int ch = 0; ch < outChans; ++ch)
            out.copyFrom (ch, start, block, ch, 0, n);
    }
    return out;
}

//==============================================================================
// Signal analysis helpers

double rms (const juce::AudioBuffer<float>& b, int ch, int start, int len)
{
    if (len <= 0) return 0.0;
    double s = 0.0;
    for (int i = start; i < start + len && i < b.getNumSamples(); ++i)
    {
        const double v = b.getSample (ch, i);
        s += v * v;
    }
    return std::sqrt (s / (double) len);
}

double meanVal (const juce::AudioBuffer<float>& b, int ch, int start, int len)
{
    if (len <= 0) return 0.0;
    double s = 0.0;
    for (int i = start; i < start + len && i < b.getNumSamples(); ++i)
        s += b.getSample (ch, i);
    return s / (double) len;
}

float peakAbs (const juce::AudioBuffer<float>& b, int ch, int start, int len)
{
    float m = 0.0f;
    for (int i = start; i < start + len && i < b.getNumSamples(); ++i)
        m = juce::jmax (m, std::abs (b.getSample (ch, i)));
    return m;
}

bool allFinite (const juce::AudioBuffer<float>& b)
{
    for (int ch = 0; ch < b.getNumChannels(); ++ch)
        for (int i = 0; i < b.getNumSamples(); ++i)
            if (! std::isfinite (b.getSample (ch, i)))
                return false;
    return true;
}

// Goertzel magnitude (amplitude estimate) at freq.
double goertzelAmp (const juce::AudioBuffer<float>& b, int ch, double freq, double sr,
                    int start, int len)
{
    if (len <= 0) return 0.0;
    const double w = 2.0 * kPi * freq / sr;
    const double coeff = 2.0 * std::cos (w);
    double s0 = 0.0, s1 = 0.0, s2 = 0.0;
    for (int i = start; i < start + len && i < b.getNumSamples(); ++i)
    {
        s0 = (double) b.getSample (ch, i) + coeff * s1 - s2;
        s2 = s1;
        s1 = s0;
    }
    const double power = s1 * s1 + s2 * s2 - coeff * s1 * s2;
    return 2.0 * std::sqrt (juce::jmax (0.0, power)) / (double) len;
}

double dbRatio (double a, double b)
{
    return 20.0 * std::log10 (juce::jmax (1.0e-12, a) / juce::jmax (1.0e-12, b));
}

int firstAbove (const juce::AudioBuffer<float>& b, int ch, float thresh, int from = 0)
{
    for (int i = from; i < b.getNumSamples(); ++i)
        if (std::abs (b.getSample (ch, i)) > thresh)
            return i;
    return -1;
}

int lastAbove (const juce::AudioBuffer<float>& b, int ch, float thresh)
{
    for (int i = b.getNumSamples() - 1; i >= 0; --i)
        if (std::abs (b.getSample (ch, i)) > thresh)
            return i;
    return -1;
}

//==============================================================================
// Fixture generation

bool writeWav (const juce::File& f, const juce::AudioBuffer<float>& buf, double sr, int bits = 24)
{
    f.deleteFile();
    juce::WavAudioFormat wav;
    std::unique_ptr<juce::FileOutputStream> stream (f.createOutputStream());
    if (stream == nullptr) return false;
    std::unique_ptr<juce::AudioFormatWriter> writer (
        wav.createWriterFor (stream.get(), sr, (unsigned int) buf.getNumChannels(), bits, {}, 0));
    if (writer == nullptr) return false;
    stream.release();
    return writer->writeFromAudioSampleBuffer (buf, 0, buf.getNumSamples());
}

juce::AudioBuffer<float> sineBuf (double freq, float amp, int numSamples, double sr, int chans = 2)
{
    juce::AudioBuffer<float> b (chans, numSamples);
    for (int i = 0; i < numSamples; ++i)
    {
        const float v = amp * (float) std::sin (2.0 * kPi * freq * i / sr);
        for (int ch = 0; ch < chans; ++ch)
            b.setSample (ch, i, v);
    }
    return b;
}

juce::AudioBuffer<float> dcBuf (float level, int numSamples, int chans = 2)
{
    juce::AudioBuffer<float> b (chans, numSamples);
    for (int ch = 0; ch < chans; ++ch)
        for (int i = 0; i < numSamples; ++i)
            b.setSample (ch, i, level);
    return b;
}

// File where slice i (each sliceLen samples) is a DC level 0.05 + 0.05*i.
juce::AudioBuffer<float> sliceDcBuf (int sliceLen, int numSlices, int chans = 2)
{
    juce::AudioBuffer<float> b (chans, sliceLen * numSlices);
    for (int i = 0; i < numSlices; ++i)
    {
        const float v = 0.05f + 0.05f * (float) i;
        for (int ch = 0; ch < chans; ++ch)
            for (int s = 0; s < sliceLen; ++s)
                b.setSample (ch, i * sliceLen + s, v);
    }
    return b;
}

// File where slice i is a sine at freqBase + freqStep*i.
juce::AudioBuffer<float> sliceToneBuf (int sliceLen, int numSlices, double sr,
                                       double freqBase, double freqStep, float amp = 0.5f)
{
    juce::AudioBuffer<float> b (2, sliceLen * numSlices);
    for (int i = 0; i < numSlices; ++i)
    {
        const double f = freqBase + freqStep * i;
        for (int s = 0; s < sliceLen; ++s)
        {
            const float v = amp * (float) std::sin (2.0 * kPi * f * s / sr);
            b.setSample (0, i * sliceLen + s, v);
            b.setSample (1, i * sliceLen + s, v);
        }
    }
    return b;
}

juce::File gTmpDir;
juce::File gOutDir;
juce::File gFixtureDir;
juce::File gVst3Path;

juce::File tmpFile (const juce::String& name) { return gTmpDir.getChildFile (name); }

// Loads buf as a WAV into a freshly prepared processor (44.1k host).
bool loadBuf (P& p, const juce::AudioBuffer<float>& buf, double sr, const juce::String& name)
{
    auto f = tmpFile (name);
    if (! writeWav (f, buf, sr))
        return false;
    return p.loadSample (f);
}

void pumpMessages (int ms)
{
    // runDispatchLoopUntil (not stopDispatchLoop, which permanently
    // poisons Message::post for the rest of the process).
    juce::MessageManager::getInstance()->runDispatchLoopUntil (ms);
}


//==============================================================================
// S1: SliceGrid math (extended beyond tests/test_slicegrid.cpp)

void testSliceGridMath()
{
    section ("S1 SliceGrid math");
    using namespace gridslice;

    const double expectedBeats[numDivisions] = { 4.0, 2.0, 1.0, 0.5, 1.0 / 3.0, 0.25, 1.0 / 6.0, 0.125, 0.0625 };
    bool beatsOk = true;
    for (int i = 0; i < numDivisions; ++i)
        beatsOk = beatsOk && std::abs (beatsForDivision (i) - expectedBeats[i]) < 1e-12;
    check (beatsOk, "all 9 division beat values");
    check (std::abs (beatsForDivision (99) - 0.25) < 1e-12, "invalid division falls back to 1/16");
    check (juce::String (divisionName (0)) == "1/1" && juce::String (divisionName (8)) == "1/64"
               && juce::String (divisionName (-1)) == "?" && juce::String (divisionName (9)) == "?",
           "division names incl. out-of-range");

    check (samplesPerSlice (0.0, 180.0, divSixteenth) == 0.0, "zero sample rate -> 0");
    check (samplesPerSlice (44100.0, 0.0, divSixteenth) == 0.0, "zero BPM -> 0");
    check (samplesPerSlice (44100.0, -120.0, divSixteenth) == 0.0, "negative BPM -> 0");
    checkNear (samplesPerSlice (96000.0, 30.0, divWhole), 768000.0, 1e-6, "96k BPM30 1/1 = 768000");
    checkNear (samplesPerSlice (44100.0, 300.0, divSixtyFourth), 551.25, 1e-9, "44.1k BPM300 1/64 = 551.25");

    // No cumulative drift over 1000 slices at an awkward BPM.
    const double len = samplesPerSlice (44100.0, 174.3, divSixteenth);
    bool driftOk = true;
    for (int i = 0; i <= 1000; i += 37)
        driftOk = driftOk && sliceStart (i, 0, len) == (long long) std::llround (i * len);
    check (driftOk, "boundaries match llround(i*len) up to slice 1000 (no drift)");

    check (numSlices (0, 0, 100.0) == 0, "empty file -> 0 slices");
    check (numSlices (100, 200, 100.0) == 0, "offset beyond end -> 0 slices");
    check (numSlices (1000, 0, 100.0) == 10, "exact division -> no phantom slice");
    check (numSlices (1001, 0, 100.0) == 11, "1 sample over -> extra slice");
    check (sliceEnd (9, 0, 100.0, 950) == 950, "last slice end clamped to file length");
    check (sliceStart (0, 500, 100.0) == 500, "offset applied to first slice");

    check (bmsNumber (0) == "01" && bmsNumber (35) == "10" && bmsNumber (1294) == "ZZ",
           "BMS base-36 boundaries");
    check (bmsNumber (1295) == "ZZ" && bmsNumber (5000) == "ZZ",
           "BMS number clamps at ZZ beyond 1295 (documented limit)");
    check (bmsNumber (-3) == "00", "BMS negative index clamps to 00");
}

//==============================================================================
// S2: parameter layout

void testParameters()
{
    section ("S2 parameters");
    P p;

    auto& params = p.getParameters();
    check ((int) params.size() == 36, "36 parameters registered");

    checkNear (getParam (p, P::pidBpm), 180.0, 0.01, "default BPM 180");
    checkNear (getParam (p, P::pidDivision), gridslice::divSixteenth, 0.01, "default division 1/16");
    checkNear (getParam (p, P::pidRootNote), 36, 0.01, "default root note 36");
    checkNear (getParam (p, P::pidFadeMs), 2.0, 0.01, "default fade 2ms");
    checkNear (getParam (p, P::pidCutoff), 18000.0, 1.0, "default cutoff 18000");
    checkNear (getParam (p, P::pidGainDb), 0.0, 0.01, "default gain 0dB");
    checkNear (getParam (p, P::pidSustain), 100.0, 0.01, "default sustain 100%");
    checkNear (getParam (p, P::pidEqMode), 0, 0.01, "default EQ mode Digital");
    checkNear (getParam (p, P::pidRevMix), 0.0, 0.01, "default reverb mix 0");
    checkNear (getParam (p, P::pidRevWidth), 100.0, 0.01, "default reverb width 100");
    checkNear (getParam (p, P::pidClipAmt), 0.0, 0.01, "default clip amount 0");
    checkNear (getParam (p, P::pidBgAspect), 1, 0.01, "default BG aspect 4:3->16:9");
    checkNear (getParam (p, P::pidSyncHost), 0, 0.01, "default sync off");

    auto* divChoice = dynamic_cast<juce::AudioParameterChoice*> (p.getApvts().getParameter (P::pidDivision));
    check (divChoice != nullptr && divChoice->choices.size() == 9, "division has 9 choices");
    auto* skinChoice = dynamic_cast<juce::AudioParameterChoice*> (p.getApvts().getParameter (P::pidSkin));
    check (skinChoice != nullptr && skinChoice->choices.size() == 4, "skin has 4 choices");
    auto* eqChoice = dynamic_cast<juce::AudioParameterChoice*> (p.getApvts().getParameter (P::pidEqMode));
    check (eqChoice != nullptr && eqChoice->choices.size() == 3, "EQ mode has 3 choices");

    // Range clamping through the host-facing API.
    setParam (p, P::pidBpm, 9999.0f);
    checkNear (getParam (p, P::pidBpm), 300.0, 0.2, "BPM clamps to 300");
    setParam (p, P::pidBpm, 1.0f);
    checkNear (getParam (p, P::pidBpm), 30.0, 0.2, "BPM clamps to 30");
    setParam (p, P::pidRootNote, 200.0f);
    checkNear (getParam (p, P::pidRootNote), 84, 0.01, "root note clamps to 84");
    setParam (p, P::pidGainDb, -100.0f);
    checkNear (getParam (p, P::pidGainDb), -24.0, 0.2, "gain clamps to -24dB");
    setParam (p, P::pidIsoLow, -100.0f);
    checkNear (getParam (p, P::pidIsoLow), -50.0, 0.2, "ISO low clamps to -50dB");

    check (p.getName() == "GridSliceXiphos", "plugin name");
    check (p.acceptsMidi() && ! p.producesMidi() && ! p.isMidiEffect(), "MIDI flags: instrument");
    check (p.getTailLengthSeconds() > 0.0, "tail length > 0 (reverb tail survives host render)");
}

//==============================================================================
// S3: sample loading

void testLoading()
{
    section ("S3 sample loading");
    P p;
    p.prepareToPlay (44100.0, 512);

    check (! p.loadSample (tmpFile ("does_not_exist.wav")), "nonexistent file rejected");
    auto txt = tmpFile ("not_audio.wav");
    txt.replaceWithText ("this is not audio");
    check (! p.loadSample (txt), "text file with .wav name rejected");
    check (p.currentSample() == nullptr, "no sample after failed loads");
    check (p.currentNumSlices() == 0, "0 slices with no sample");

    const int v0 = p.getSampleVersion();
    check (loadBuf (p, sineBuf (440.0, 0.5f, 44100, 44100.0), 44100.0, "sine44.wav"), "stereo 44.1k WAV loads");
    check (p.getSampleVersion() == v0 + 1, "sample version increments");
    check (p.currentSample() != nullptr && p.currentSample()->name == "sine44.wav", "sample name stored");
    checkNear (p.currentSample()->sampleRate, 44100.0, 0.01, "sample rate stored");

    check (loadBuf (p, sineBuf (440.0, 0.5f, 48000, 48000.0, 1), 48000.0, "mono48.wav"), "mono 48k WAV loads");
    check (p.currentSample()->buffer.getNumChannels() == 1, "mono channel count preserved");
    check (p.getSampleVersion() == v0 + 2, "reload replaces sample + version++");

    // 16-bit and float WAVs.
    auto f16 = tmpFile ("sine16.wav");
    check (writeWav (f16, sineBuf (440.0, 0.5f, 22050, 44100.0), 44100.0, 16) && p.loadSample (f16),
           "16-bit WAV loads");
    auto f32 = tmpFile ("sine32.wav");
    check (writeWav (f32, sineBuf (440.0, 0.5f, 22050, 44100.0), 44100.0, 32) && p.loadSample (f32),
           "32-bit WAV loads");

    // Empty WAV (valid header, zero samples).
    auto fEmpty = tmpFile ("empty.wav");
    {
        juce::AudioBuffer<float> empty (2, 0);
        writeWav (fEmpty, empty, 44100.0);
    }
    check (! p.loadSample (fEmpty), "zero-length WAV rejected");

    // AIFF / FLAC / OGG written by JUCE formats.
    auto writeWith = [&] (juce::AudioFormat& fmt, const juce::String& name, int bits)
    {
        auto f = tmpFile (name);
        f.deleteFile();
        std::unique_ptr<juce::FileOutputStream> stream (f.createOutputStream());
        if (stream == nullptr) return false;
        std::unique_ptr<juce::AudioFormatWriter> w (
            fmt.createWriterFor (stream.get(), 44100.0, 2, bits, {}, 0));
        if (w == nullptr) return false;
        stream.release();
        return w->writeFromAudioSampleBuffer (sineBuf (440.0, 0.5f, 22050, 44100.0), 0, 22050);
    };
    juce::AiffAudioFormat aiff;
    check (writeWith (aiff, "sine.aiff", 16) && p.loadSample (tmpFile ("sine.aiff")), "AIFF loads");
    juce::FlacAudioFormat flac;
    check (writeWith (flac, "sine.flac", 16) && p.loadSample (tmpFile ("sine.flac")), "FLAC loads");
    juce::OggVorbisAudioFormat ogg;
    check (writeWith (ogg, "sine.ogg", 16) && p.loadSample (tmpFile ("sine.ogg")), "OGG loads");

    // ffmpeg-generated fixtures (MP3 etc.) when present.
    if (gFixtureDir.isDirectory())
    {
        for (auto& f : gFixtureDir.findChildFiles (juce::File::findFiles, false))
        {
            const bool ok = p.loadSample (f);
            check (ok, ("fixture loads: " + f.getFileName()).toRawUTF8());
            if (ok)
                check (p.currentSample()->buffer.getNumSamples() > 0,
                       ("fixture has samples: " + f.getFileName()).toRawUTF8());
        }
    }

    // NaN/Inf samples in a float WAV must not poison the plugin.
    {
        juce::AudioBuffer<float> bad (2, 44100);
        bad.clear();
        bad.setSample (0, 100, std::numeric_limits<float>::quiet_NaN());
        bad.setSample (1, 200, std::numeric_limits<float>::infinity());
        for (int i = 1000; i < 44100; ++i)
        {
            const float v = 0.5f * (float) std::sin (2.0 * kPi * 440.0 * i / 44100.0);
            bad.setSample (0, i, v);
            bad.setSample (1, i, v);
        }
        auto fBad = tmpFile ("nan.wav");
        check (writeWav (fBad, bad, 44100.0, 32) && p.loadSample (fBad), "float WAV with NaN/Inf loads");
        setParam (p, P::pidBpm, 60.0f);
        setParam (p, P::pidDivision, 0.0f); // 1/1 -> one long slice
        setParam (p, P::pidFilterType, 1.0f); // LP through IIR state
        auto out = render (p, 44100, { noteOn (0, 36) });
        check (allFinite (out), "output stays finite with NaN/Inf in source (sanitised)");
        check (rms (out, 0, 20000, 10000) > 0.05, "audio still audible after NaN region");
    }
}

//==============================================================================
// S4: grid computation through the processor + host sync

class TestPlayHead final : public juce::AudioPlayHead
{
public:
    double bpm = 120.0;
    bool hasBpm = true;
    juce::Optional<PositionInfo> getPosition() const override
    {
        PositionInfo info;
        if (hasBpm)
            info.setBpm (bpm);
        return info;
    }
};

void testGridAndSync()
{
    section ("S4 grid + host sync");
    P p;
    p.prepareToPlay (44100.0, 512);
    check (loadBuf (p, dcBuf (0.5f, 44100), 44100.0, "grid.wav"), "grid fixture loads");

    setParam (p, P::pidBpm, 180.0f);
    setParam (p, P::pidDivision, (float) gridslice::divSixteenth);
    checkNear (p.currentSliceLengthSamples(), 3675.0, 1e-6, "180/16th slice = 3675 samples");
    check (p.currentNumSlices() == 12, "1s at 180/16th = 12 slices");
    check (p.sliceStartSamples (11) == 40425 && p.sliceEndSamples (11) == 44100, "last slice bounds");

    // Every division at BPM 120 on a 1-second file.
    const int expected120[gridslice::numDivisions] = { 1, 1, 2, 4, 6, 8, 12, 16, 32 };
    bool divOk = true;
    setParam (p, P::pidBpm, 120.0f);
    for (int d = 0; d < gridslice::numDivisions; ++d)
    {
        setParam (p, P::pidDivision, (float) d);
        divOk = divOk && p.currentNumSlices() == expected120[d];
    }
    check (divOk, "slice counts for all 9 divisions at BPM120/1s");

    setParam (p, P::pidBpm, 30.0f);
    setParam (p, P::pidDivision, (float) gridslice::divWhole);
    check (p.currentNumSlices() == 1, "BPM30 1/1 on 1s file = 1 slice (slice longer than file)");

    setParam (p, P::pidBpm, 300.0f);
    setParam (p, P::pidDivision, (float) gridslice::divSixtyFourth);
    check (p.currentNumSlices() == 80, "BPM300 1/64 on 1s = 80 slices");

    setParam (p, P::pidBpm, 180.0f);
    setParam (p, P::pidDivision, (float) gridslice::divSixteenth);
    setParam (p, P::pidOffsetMs, 100.0f);
    check (p.sliceStartSamples (0) == 4410, "offset 100ms = 4410 samples");
    check (p.currentNumSlices() == 11, "offset 100ms -> 11 slices");
    setParam (p, P::pidOffsetMs, 2000.0f);
    check (p.currentNumSlices() == 0, "offset beyond file end -> 0 slices");
    setParam (p, P::pidOffsetMs, 0.0f);

    // Host sync.
    TestPlayHead ph;
    p.setPlayHead (&ph);
    setParam (p, P::pidSyncHost, 1.0f);
    render (p, 512); // one block to pick up host BPM
    checkNear (p.effectiveBpm(), 120.0, 0.01, "sync on: host BPM 120 wins");
    check (p.currentNumSlices() == 8, "sync on: slices follow host BPM");
    ph.bpm = 90.0;
    render (p, 512);
    checkNear (p.effectiveBpm(), 90.0, 0.01, "sync on: host BPM change tracked");
    ph.bpm = 500.0; // out of the accepted 20..400 window
    render (p, 512);
    checkNear (p.effectiveBpm(), 180.0, 0.01, "host BPM 500 rejected -> manual BPM");
    ph.hasBpm = false;
    ph.bpm = 120.0;
    render (p, 512);
    checkNear (p.effectiveBpm(), 180.0, 0.01, "no host BPM -> manual BPM");
    setParam (p, P::pidSyncHost, 0.0f);
    ph.hasBpm = true;
    render (p, 512);
    checkNear (p.effectiveBpm(), 180.0, 0.01, "sync off: manual BPM");
    p.setPlayHead (nullptr);
}


//==============================================================================
// S5: MIDI playback

void testMidiPlayback()
{
    section ("S5 MIDI playback");
    P p;
    p.prepareToPlay (44100.0, 512);
    check (loadBuf (p, sliceDcBuf (3675, 12), 44100.0, "slicedc.wav"), "slice-DC fixture loads");
    setParam (p, P::pidBpm, 180.0f);
    setParam (p, P::pidDivision, (float) gridslice::divSixteenth);
    setParam (p, P::pidFadeMs, 0.0f); // 1-sample attack/release for clean levels

    // Slice i DC level = 0.05 + 0.05*i. Measure mid-slice mean.
    auto out0 = render (p, 3675, { noteOn (0, 36) });
    checkNear (meanVal (out0, 0, 1000, 1000), 0.05, 0.005, "note36 -> slice0 level 0.05");
    auto out5 = render (p, 3675, { noteOn (0, 41) });
    checkNear (meanVal (out5, 0, 1000, 1000), 0.30, 0.005, "note41 -> slice5 level 0.30");
    auto out11 = render (p, 3675, { noteOn (0, 47) });
    checkNear (meanVal (out11, 0, 1000, 1000), 0.60, 0.005, "note47 -> slice11 level 0.60");

    check (peakAbs (render (p, 3675, { noteOn (0, 35) }), 0, 0, 3675) < 1e-6f, "note below root -> silence");
    check (peakAbs (render (p, 3675, { noteOn (0, 48) }), 0, 0, 3675) < 1e-6f, "note beyond last slice -> silence");
    check (peakAbs (render (p, 3675, { noteOn (0, 127) }), 0, 0, 3675) < 1e-6f, "note127 -> silence");

    setParam (p, P::pidRootNote, 60.0f);
    checkNear (meanVal (render (p, 3675, { noteOn (0, 60) }), 0, 1000, 1000), 0.05, 0.005,
               "root60: note60 -> slice0");
    check (peakAbs (render (p, 3675, { noteOn (0, 36) }), 0, 0, 3675) < 1e-6f, "root60: note36 -> silence");
    setParam (p, P::pidRootNote, 36.0f);

    auto outVel = render (p, 3675, { noteOn (0, 47, 0.5f) });
    checkNear (meanVal (outVel, 0, 1000, 1000), 0.30, 0.01, "velocity 0.5 halves level");
    auto outVelLow = render (p, 3675, { noteOn (0, 47, 0.25f) });
    checkNear (meanVal (outVelLow, 0, 1000, 1000), 0.15, 0.01, "velocity 0.25 quarters level");

    // No bleed past slice end.
    auto outBleed = render (p, 3675 * 2, { noteOn (0, 36) });
    check (peakAbs (outBleed, 0, 3675 + 10, 3675 - 10) < 1e-6f, "no bleed into next slice after end");
    check (lastAbove (outBleed, 0, 0.01f) <= 3675 + 2, "slice stops at its end sample");

    // Sample-accurate MIDI timing: note at sample 400 must not sound before 400.
    auto outTiming = render (p, 2048, { noteOn (400, 47) }, 512);
    const int first = firstAbove (outTiming, 0, 0.01f);
    check (first >= 398 && first <= 410, "note-on at sample 400 starts at ~400 (sample-accurate)");
    p.prepareToPlay (44100.0, 512); // clear the still-playing voice from outTiming
    auto outTiming2 = render (p, 4096, { noteOn (1500, 47) }, 512);
    const int first2 = firstAbove (outTiming2, 0, 0.01f);
    check (first2 >= 1498 && first2 <= 1510, "note-on at sample 1500 starts at ~1500");

    // Playing-slice indicator + audition.
    render (p, 512, { noteOn (0, 41) });
    check (p.getCurrentlyPlayingSlice() == 5, "playing slice indicator = 5");
    render (p, 44100); // let it finish
    check (p.getCurrentlyPlayingSlice() == -1, "playing slice indicator clears after end");
    p.auditionSlice (3);
    auto outAud = render (p, 3675);
    checkNear (meanVal (outAud, 0, 1000, 1000), 0.20, 0.005, "auditionSlice(3) plays slice3");
    check (p.getCurrentlyPlayingSlice() == 3 || p.getCurrentlyPlayingSlice() == -1,
           "audition updates playing indicator");
    render (p, 44100);
    p.auditionSlice (99);
    check (peakAbs (render (p, 2048), 0, 0, 2048) < 1e-6f, "audition out-of-range -> silence");

    // Retrigger same slice overlaps (polyphonic).
    auto outRe = render (p, 3675, { noteOn (0, 47), noteOn (1000, 47) });
    checkNear (meanVal (outRe, 0, 2000, 1000), 1.20, 0.02, "retrigger overlaps: two voices sum");

    // Two different slices sum.
    auto outTwo = render (p, 3675, { noteOn (0, 36), noteOn (0, 47) });
    checkNear (meanVal (outTwo, 0, 1000, 1000), 0.65, 0.01, "two slices sum (0.05+0.60)");

    // Sequential notes at slice boundaries (staircase pattern).
    std::vector<MidiEventSpec> stairs;
    for (int i = 0; i < 12; ++i)
        stairs.push_back (noteOn (i * 3675, 36 + i));
    auto outStairs = render (p, 3675 * 12, stairs);
    bool stairsOk = true;
    for (int i = 0; i < 12; ++i)
        stairsOk = stairsOk
                   && std::abs (meanVal (outStairs, 0, i * 3675 + 1000, 1000) - (0.05 + 0.05 * i)) < 0.01;
    check (stairsOk, "staircase pattern plays slices 0..11 in order");

    // Mono file -> both output channels; stereo file keeps channels separate.
    P pm;
    pm.prepareToPlay (44100.0, 512);
    check (loadBuf (pm, dcBuf (0.4f, 44100, 1), 44100.0, "mono.wav"), "mono fixture loads");
    setParam (pm, P::pidFadeMs, 0.0f);
    auto outMono = render (pm, 3675, { noteOn (0, 36) });
    checkNear (meanVal (outMono, 1, 1000, 1000), 0.4, 0.005, "mono file sounds on right channel too");

    P ps;
    ps.prepareToPlay (44100.0, 512);
    {
        juce::AudioBuffer<float> st (2, 44100);
        for (int i = 0; i < 44100; ++i)
        {
            st.setSample (0, i, 0.5f * (float) std::sin (2.0 * kPi * 440.0 * i / 44100.0));
            st.setSample (1, i, 0.5f * (float) std::sin (2.0 * kPi * 880.0 * i / 44100.0));
        }
        check (loadBuf (ps, st, 44100.0, "stereo.wav"), "stereo fixture loads");
    }
    setParam (ps, P::pidFadeMs, 0.0f);
    setParam (ps, P::pidBpm, 60.0f);
    setParam (ps, P::pidDivision, (float) gridslice::divWhole);
    auto outSt = render (ps, 22050, { noteOn (0, 36) });
    check (goertzelAmp (outSt, 0, 440.0, 44100.0, 5000, 10000) > 0.4
               && goertzelAmp (outSt, 0, 880.0, 44100.0, 5000, 10000) < 0.05,
           "stereo: left = 440Hz only");
    check (goertzelAmp (outSt, 1, 880.0, 44100.0, 5000, 10000) > 0.4
               && goertzelAmp (outSt, 1, 440.0, 44100.0, 5000, 10000) < 0.05,
           "stereo: right = 880Hz only");

    // Sample-rate conversion: 48k file on 44.1k host keeps pitch + duration.
    P pr;
    pr.prepareToPlay (44100.0, 512);
    check (loadBuf (pr, sineBuf (440.0, 0.5f, 48000, 48000.0), 48000.0, "sine48.wav"), "48k fixture loads");
    setParam (pr, P::pidFadeMs, 0.0f);
    setParam (pr, P::pidBpm, 120.0f);
    setParam (pr, P::pidDivision, (float) gridslice::divQuarter); // 24000 file samples = 0.5s
    auto outSr = render (pr, 44100, { noteOn (0, 36) });
    const int endSr = lastAbove (outSr, 0, 0.01f);
    check (endSr > 21500 && endSr < 22600, "48k file: 0.5s slice lasts ~22050 host samples");
    int crossings = 0;
    for (int i = 5000; i < 15000; ++i)
        if (outSr.getSample (0, i - 1) < 0.0f && outSr.getSample (0, i) >= 0.0f)
            ++crossings;
    checkNear ((double) crossings * 44100.0 / 10000.0, 440.0, 8.0, "48k file: pitch preserved at 440Hz");
}

//==============================================================================
// S5b: polyphony / voice stealing

void testPolyphony()
{
    section ("S5b polyphony");
    P p;
    p.prepareToPlay (44100.0, 512);
    // 40 slices, slice i = sine 150 + 40*i Hz.
    check (loadBuf (p, sliceToneBuf (3675, 40, 44100.0, 150.0, 40.0), 44100.0, "tones.wav"),
           "tone-slice fixture loads");
    setParam (p, P::pidFadeMs, 0.0f);

    auto presentFreqs = [&] (const juce::AudioBuffer<float>& out)
    {
        std::vector<int> present;
        for (int i = 0; i < 40; ++i)
            if (goertzelAmp (out, 0, 150.0 + 40.0 * i, 44100.0, 500, 2500) > 0.08)
                present.push_back (i);
        return present;
    };

    std::vector<MidiEventSpec> notes32;
    for (int i = 0; i < 32; ++i)
        notes32.push_back (noteOn (0, 36 + i, 0.3f));
    auto present32 = presentFreqs (render (p, 3675, notes32));
    check ((int) present32.size() == 32, "32 simultaneous notes all sound (32 voices)");

    std::vector<MidiEventSpec> notes40;
    for (int i = 0; i < 40; ++i)
        notes40.push_back (noteOn (0, 36 + i, 0.3f));
    auto present40 = presentFreqs (render (p, 3675, notes40));
    check ((int) present40.size() == 32, "40 simultaneous notes -> 32 voices sound");
    bool oldestStolen = present40.size() == 32 && present40.front() == 8 && present40.back() == 39;
    check (oldestStolen, "voice stealing drops the 8 oldest notes (keeps 8..39)");
}

//==============================================================================
// S6: envelope (ADSR + fade fallback + gate)

void testEnvelope()
{
    section ("S6 envelope");
    P p;
    p.prepareToPlay (44100.0, 512);
    check (loadBuf (p, dcBuf (0.8f, 88200), 44100.0, "dc2s.wav"), "DC fixture loads");
    setParam (p, P::pidBpm, 60.0f);
    setParam (p, P::pidDivision, (float) gridslice::divWhole); // slice0 = 176400 > file: whole file
    const auto ms = [] (double m) { return (int) std::llround (m * 44.1); };

    // Attack 100ms.
    setParam (p, P::pidFadeMs, 0.0f);
    setParam (p, P::pidAttack, 100.0f);
    setParam (p, P::pidDecay, 0.0f);
    setParam (p, P::pidSustain, 100.0f);
    setParam (p, P::pidRelease, 0.0f);
    auto outAtk = render (p, 88200, { noteOn (0, 36) });
    checkNear (outAtk.getSample (0, ms (50)), 0.4, 0.04, "attack 100ms: ~50% at 50ms");
    checkNear (outAtk.getSample (0, ms (110)), 0.8, 0.02, "attack 100ms: full at 110ms");

    // Decay 200ms to sustain 50%.
    setParam (p, P::pidAttack, 10.0f);
    setParam (p, P::pidDecay, 200.0f);
    setParam (p, P::pidSustain, 50.0f);
    auto outDec = render (p, 88200, { noteOn (0, 36) });
    checkNear (outDec.getSample (0, ms (12)), 0.8, 0.03, "decay: peak at attack end");
    checkNear (outDec.getSample (0, ms (115)), 0.6, 0.04, "decay 200ms: ~75% midway");
    checkNear (outDec.getSample (0, ms (400)), 0.4, 0.02, "sustain 50% holds");

    // Gate release 100ms after note-off at 300ms.
    setParam (p, P::pidPlayMode, 1.0f); // Gate
    setParam (p, P::pidDecay, 0.0f);
    setParam (p, P::pidSustain, 100.0f);
    setParam (p, P::pidRelease, 100.0f);
    auto outGate = render (p, 88200, { noteOn (0, 36), noteOff (ms (300), 36) });
    checkNear (outGate.getSample (0, ms (290)), 0.8, 0.02, "gate: full before note-off");
    checkNear (outGate.getSample (0, ms (350)), 0.4, 0.04, "gate: ~50% at release midpoint");
    check (peakAbs (outGate, 0, ms (450), ms (100)) < 0.01f, "gate: silent after release");

    // One-Shot ignores note-off.
    setParam (p, P::pidPlayMode, 0.0f);
    auto outOne = render (p, 88200, { noteOn (0, 36), noteOff (ms (300), 36) });
    checkNear (outOne.getSample (0, ms (500)), 0.8, 0.02, "one-shot: note-off ignored");

    // Velocity-0 note-on acts as note-off in gate mode.
    setParam (p, P::pidPlayMode, 1.0f);
    auto outVel0 = render (p, 88200, { noteOn (0, 36), noteOn (ms (300), 36, 0.0f) });
    check (peakAbs (outVel0, 0, ms (500), ms (100)) < 0.01f, "gate: velocity-0 note-on releases");

    // All Notes Off (CC123) stops even one-shot voices; All Sound Off too.
    setParam (p, P::pidPlayMode, 0.0f);
    setParam (p, P::pidRelease, 50.0f);
    auto outAno = render (p, 88200, { noteOn (0, 36), cc (ms (300), 123, 0) });
    check (peakAbs (outAno, 0, ms (500), ms (100)) < 0.01f, "CC123 All Notes Off stops voice");
    auto outAso = render (p, 88200, { noteOn (0, 36), cc (ms (300), 120, 0) });
    check (peakAbs (outAso, 0, ms (500), ms (100)) < 0.01f, "CC120 All Sound Off stops voice");

    // Fade fallback: attack/release 0 -> fade time (10ms) shapes the envelope.
    setParam (p, P::pidAttack, 0.0f);
    setParam (p, P::pidRelease, 0.0f);
    setParam (p, P::pidFadeMs, 10.0f);
    auto outFade = render (p, 88200, { noteOn (0, 36) });
    checkNear (outFade.getSample (0, ms (5)), 0.4, 0.05, "fade fallback: attack follows fade 10ms");
    checkNear (outFade.getSample (0, ms (20)), 0.8, 0.02, "fade fallback: full after fade");
    setParam (p, P::pidPlayMode, 1.0f);
    auto outFadeRel = render (p, 88200, { noteOn (0, 36), noteOff (ms (300), 36) });
    check (peakAbs (outFadeRel, 0, ms (340), ms (50)) < 0.01f, "fade fallback: release follows fade 10ms");

    // Long release must not silence a short slice (release > slice length).
    P p2;
    p2.prepareToPlay (44100.0, 512);
    check (loadBuf (p2, sliceDcBuf (3675, 12), 44100.0, "slicedc2.wav"), "short-slice fixture loads");
    setParam (p2, P::pidFadeMs, 2.0f);
    setParam (p2, P::pidRelease, 500.0f);
    setParam (p2, P::pidSustain, 100.0f);
    auto outLongRel = render (p2, 3675, { noteOn (0, 47) });
    check (meanVal (outLongRel, 0, 1000, 1000) > 0.25,
           "release 500ms on 83ms slice: slice still audible (attack not swallowed)");

    // Sustain 0 with decay: decays to silence inside the slice.
    setParam (p, P::pidPlayMode, 0.0f);
    setParam (p, P::pidAttack, 5.0f);
    setParam (p, P::pidDecay, 100.0f);
    setParam (p, P::pidSustain, 0.0f);
    setParam (p, P::pidRelease, 0.0f);
    setParam (p, P::pidFadeMs, 0.0f);
    auto outSus0 = render (p, 88200, { noteOn (0, 36) });
    check (outSus0.getSample (0, ms (8)) > 0.6f, "sustain0: attack peak present");
    check (peakAbs (outSus0, 0, ms (300), ms (200)) < 0.01f, "sustain0: silent after decay");
}


//==============================================================================
// S7: filter + gain

void testFilterAndGain()
{
    section ("S7 filter + gain");
    P p;
    p.prepareToPlay (44100.0, 512);
    setParam (p, P::pidFadeMs, 0.0f);
    setParam (p, P::pidBpm, 60.0f);
    setParam (p, P::pidDivision, (float) gridslice::divWhole);
    const int settle = 4410, meas = 22050;

    auto renderSine = [&] (double freq)
    {
        loadBuf (p, sineBuf (freq, 0.5f, 88200, 44100.0), 44100.0, "fsine.wav");
        p.prepareToPlay (44100.0, 512); // reset voices + filter state between renders
        return render (p, 44100, { noteOn (0, 36) });
    };

    // LowPass 500Hz on 5kHz.
    setParam (p, P::pidFilterType, 0.0f);
    const double ref5k = rms (renderSine (5000.0), 0, settle, meas);
    setParam (p, P::pidFilterType, 1.0f);
    setParam (p, P::pidCutoff, 500.0f);
    setParam (p, P::pidResonance, 0.7f);
    const double lp5k = rms (renderSine (5000.0), 0, settle, meas);
    check (dbRatio (lp5k, ref5k) < -20.0, "LP 500Hz attenuates 5kHz by >20dB");
    const double lp100 = rms (renderSine (100.0), 0, settle, meas);
    setParam (p, P::pidFilterType, 0.0f);
    const double ref100 = rms (renderSine (100.0), 0, settle, meas);
    check (dbRatio (lp100, ref100) > -3.0, "LP 500Hz passes 100Hz");

    // HighPass 500Hz on 100Hz.
    setParam (p, P::pidFilterType, 2.0f);
    setParam (p, P::pidCutoff, 500.0f);
    const double hp100 = rms (renderSine (100.0), 0, settle, meas);
    check (dbRatio (hp100, ref100) < -20.0, "HP 500Hz attenuates 100Hz by >20dB");
    const double hp5k = rms (renderSine (5000.0), 0, settle, meas);
    check (dbRatio (hp5k, ref5k) > -3.0, "HP 500Hz passes 5kHz");

    // BandPass at 1kHz.
    setParam (p, P::pidFilterType, 3.0f);
    setParam (p, P::pidCutoff, 1000.0f);
    setParam (p, P::pidResonance, 2.0f);
    setParam (p, P::pidFilterType, 0.0f);
    const double ref1k = rms (renderSine (1000.0), 0, settle, meas);
    setParam (p, P::pidFilterType, 3.0f);
    const double bp1k = rms (renderSine (1000.0), 0, settle, meas);
    check (dbRatio (bp1k, ref1k) > -6.0, "BP 1kHz passes 1kHz");
    const double bp100 = rms (renderSine (100.0), 0, settle, meas);
    check (dbRatio (bp100, ref100) < -15.0, "BP 1kHz attenuates 100Hz by >15dB");

    // Resonance boosts at the cutoff.
    setParam (p, P::pidFilterType, 1.0f);
    setParam (p, P::pidCutoff, 1000.0f);
    setParam (p, P::pidResonance, 0.5f);
    const double lpQlo = rms (renderSine (1000.0), 0, settle, meas);
    setParam (p, P::pidResonance, 8.0f);
    const double lpQhi = rms (renderSine (1000.0), 0, settle, meas);
    check (lpQhi > lpQlo * 1.5, "resonance Q8 boosts cutoff frequency vs Q0.5");

    // Filter Off is transparent.
    setParam (p, P::pidFilterType, 0.0f);
    auto outOff = renderSine (1000.0);
    checkNear (rms (outOff, 0, settle, meas), 0.5 / std::sqrt (2.0), 0.01, "filter Off: RMS = dry sine");

    // Gain.
    loadBuf (p, dcBuf (0.4f, 88200), 44100.0, "gdc.wav");
    auto renderDc = [&]
    {
        p.prepareToPlay (44100.0, 512);
        return render (p, 22050, { noteOn (0, 36) });
    };
    setParam (p, P::pidGainDb, 6.0206f);
    checkNear (meanVal (renderDc(), 0, 5000, 5000), 0.8, 0.01,
               "gain +6.02dB doubles level");
    setParam (p, P::pidGainDb, -24.0f);
    checkNear (meanVal (renderDc(), 0, 5000, 5000), 0.4 * 0.0631, 0.002,
               "gain -24dB scales level");
    setParam (p, P::pidGainDb, 12.0f);
    checkNear (meanVal (renderDc(), 0, 5000, 5000), 0.4 * 3.981, 0.02,
               "gain +12dB scales level (no clipper)");
    setParam (p, P::pidGainDb, 0.0f);
}

//==============================================================================
// S8: EQ (Digital / N) + ISO

void testEqIso()
{
    section ("S8 EQ + ISO");
    P p;
    p.prepareToPlay (44100.0, 512);
    setParam (p, P::pidFadeMs, 0.0f);
    setParam (p, P::pidBpm, 60.0f);
    setParam (p, P::pidDivision, (float) gridslice::divWhole);
    const int settle = 4410, meas = 22050;

    auto renderSine = [&] (double freq, float amp = 0.3f)
    {
        loadBuf (p, sineBuf (freq, amp, 88200, 44100.0), 44100.0, "eqsine.wav");
        p.prepareToPlay (44100.0, 512); // reset voices + EQ/ISO filter state
        return render (p, 44100, { noteOn (0, 36) });
    };
    auto resetEq = [&]
    {
        setParam (p, P::pidEqMode, 0.0f);
        setParam (p, P::pidEqLowGain, 0.0f);
        setParam (p, P::pidEqMidGain, 0.0f);
        setParam (p, P::pidEqHighGain, 0.0f);
        setParam (p, P::pidEqLowFreq, 100.0f);
        setParam (p, P::pidEqMidFreq, 1000.0f);
        setParam (p, P::pidEqHighFreq, 8000.0f);
        setParam (p, P::pidIsoLow, 0.0f);
        setParam (p, P::pidIsoMid, 0.0f);
        setParam (p, P::pidIsoHigh, 0.0f);
    };

    resetEq();
    const double dry50 = rms (renderSine (50.0), 0, settle, meas);
    const double dry1k = rms (renderSine (1000.0), 0, settle, meas);
    const double dry12k = rms (renderSine (12000.0), 0, settle, meas);

    // Digital flat = true bypass (bit-identical to dry render).
    {
        loadBuf (p, sineBuf (1000.0, 0.3f, 88200, 44100.0), 44100.0, "eqsine.wav");
        p.prepareToPlay (44100.0, 512);
        auto a = render (p, 22050, { noteOn (0, 36) });
        setParam (p, P::pidEqLowGain, 0.04f); // below the 0.05 bypass threshold
        p.prepareToPlay (44100.0, 512);
        auto b = render (p, 22050, { noteOn (0, 36) });
        bool identical = true;
        for (int i = 0; i < 22050; ++i)
            identical = identical && a.getSample (0, i) == b.getSample (0, i);
        check (identical, "Digital flat (+0.04dB) is a true bypass");
        setParam (p, P::pidEqLowGain, 0.0f);
    }

    // Low shelf.
    setParam (p, P::pidEqLowGain, 15.0f);
    check (dbRatio (rms (renderSine (50.0), 0, settle, meas), dry50) > 10.0, "EQ Low +15 boosts 50Hz >10dB");
    setParam (p, P::pidEqLowGain, -15.0f);
    check (dbRatio (rms (renderSine (50.0), 0, settle, meas), dry50) < -10.0, "EQ Low -15 cuts 50Hz >10dB");
    // Low freq param moves the shelf.
    setParam (p, P::pidEqLowGain, 15.0f);
    setParam (p, P::pidEqLowFreq, 400.0f);
    const double low400at200 = rms (renderSine (200.0), 0, settle, meas);
    setParam (p, P::pidEqLowFreq, 40.0f);
    const double low40at200 = rms (renderSine (200.0), 0, settle, meas);
    check (low400at200 > low40at200 * 1.3, "EQ Low Freq param moves shelf (400Hz affects 200Hz more)");
    resetEq();

    // Mid peak.
    setParam (p, P::pidEqMidGain, 15.0f);
    checkRange (dbRatio (rms (renderSine (1000.0), 0, settle, meas), dry1k), 13.0, 16.5,
                "EQ Mid +15 at 1kHz centre = ~+15dB");
    check (dbRatio (rms (renderSine (12000.0), 0, settle, meas), dry12k) < 3.0,
           "EQ Mid +15 barely affects 12kHz");
    setParam (p, P::pidEqMidGain, -15.0f);
    checkRange (dbRatio (rms (renderSine (1000.0), 0, settle, meas), dry1k), -16.5, -13.0,
                "EQ Mid -15 at centre = ~-15dB");
    resetEq();

    // High shelf.
    setParam (p, P::pidEqHighGain, 15.0f);
    check (dbRatio (rms (renderSine (12000.0), 0, settle, meas), dry12k) > 10.0, "EQ High +15 boosts 12kHz >10dB");
    setParam (p, P::pidEqHighGain, -15.0f);
    check (dbRatio (rms (renderSine (12000.0), 0, settle, meas), dry12k) < -10.0, "EQ High -15 cuts 12kHz >10dB");
    resetEq();

    // N mode: saturation harmonics + wider mid Q.
    setParam (p, P::pidEqMode, 1.0f);
    auto outN = renderSine (1000.0, 0.8f);
    const double nFund = goertzelAmp (outN, 0, 1000.0, 44100.0, settle, meas);
    const double n3rd = goertzelAmp (outN, 0, 3000.0, 44100.0, settle, meas);
    check (dbRatio (n3rd, nFund) > -45.0, "N mode adds tanh harmonics (3rd > -45dB rel)");
    setParam (p, P::pidEqMode, 0.0f);
    auto outD = renderSine (1000.0, 0.8f);
    const double dFund = goertzelAmp (outD, 0, 1000.0, 44100.0, settle, meas);
    const double d3rd = goertzelAmp (outD, 0, 3000.0, 44100.0, settle, meas);
    check (dbRatio (d3rd, dFund) < -70.0, "Digital mode stays clean (3rd < -70dB rel)");

    setParam (p, P::pidEqMidGain, 15.0f);
    const double dig2k = rms (renderSine (2000.0), 0, settle, meas);
    setParam (p, P::pidEqMode, 1.0f);
    const double n2k = rms (renderSine (2000.0), 0, settle, meas);
    check (n2k > dig2k * 1.15, "N mode mid Q is wider (more gain an octave away)");
    resetEq();

    // ISO: flat sum.
    setParam (p, P::pidEqMode, 2.0f);
    const double isoFlat100 = rms (renderSine (100.0), 0, settle, meas);
    setParam (p, P::pidEqMode, 0.0f);
    const double dry100 = rms (renderSine (100.0), 0, settle, meas);
    checkRange (dbRatio (isoFlat100, dry100), -1.5, 1.5, "ISO all-0dB sums flat at 100Hz");
    setParam (p, P::pidEqMode, 2.0f);
    checkRange (dbRatio (rms (renderSine (1000.0), 0, settle, meas), dry1k), -1.5, 1.5,
                "ISO all-0dB sums flat at 1kHz");
    checkRange (dbRatio (rms (renderSine (10000.0), 0, settle, meas), rms (renderSine (10000.0), 0, settle, meas)), -0.01, 0.01,
                "ISO render is deterministic");

    // ISO full kills.
    setParam (p, P::pidIsoLow, -50.0f);
    check (dbRatio (rms (renderSine (60.0), 0, settle, meas), rms (renderSine (60.0), 0, settle, meas)) < 0.01,
           "ISO kill render deterministic (60Hz)");
    {
        setParam (p, P::pidIsoLow, 0.0f);
        const double ref60 = rms (renderSine (60.0), 0, settle, meas);
        setParam (p, P::pidIsoLow, -50.0f);
        const double kill60 = rms (renderSine (60.0), 0, settle, meas);
        check (dbRatio (kill60, ref60) < -20.0, "ISO Low kill: 60Hz down >20dB");
        const double kill100 = rms (renderSine (100.0), 0, settle, meas);
        check (dbRatio (kill100, dry100) < -15.0, "ISO Low kill: 100Hz down >15dB");
        setParam (p, P::pidIsoLow, 0.0f);
    }
    setParam (p, P::pidIsoMid, -50.0f);
    check (dbRatio (rms (renderSine (1000.0), 0, settle, meas), dry1k) < -20.0,
           "ISO Mid kill: 1kHz down >20dB");
    setParam (p, P::pidIsoMid, 0.0f);
    setParam (p, P::pidIsoHigh, -50.0f);
    const double dry10k = dry12k; // close enough as reference family; recompute below
    {
        setParam (p, P::pidIsoHigh, 0.0f);
        const double ref10k = rms (renderSine (10000.0), 0, settle, meas);
        setParam (p, P::pidIsoHigh, -50.0f);
        const double kill10k = rms (renderSine (10000.0), 0, settle, meas);
        check (dbRatio (kill10k, ref10k) < -20.0, "ISO High kill: 10kHz down >20dB");
        (void) dry10k;
    }
    setParam (p, P::pidIsoHigh, 0.0f);

    // ISO boost +6.
    setParam (p, P::pidIsoLow, 6.0f);
    {
        setParam (p, P::pidIsoLow, 0.0f);
        const double ref60 = rms (renderSine (60.0), 0, settle, meas);
        setParam (p, P::pidIsoLow, 6.0f);
        checkRange (dbRatio (rms (renderSine (60.0), 0, settle, meas), ref60), 4.0, 7.5,
                    "ISO Low +6 boosts 60Hz by ~6dB");
    }
    resetEq();
}

//==============================================================================
// S9: reverb + clipper

void testReverbClipper()
{
    section ("S9 reverb + clipper");
    P p;
    p.prepareToPlay (44100.0, 512);
    setParam (p, P::pidFadeMs, 0.0f);
    setParam (p, P::pidBpm, 180.0f);
    setParam (p, P::pidDivision, (float) gridslice::divSixteenth); // 3675-sample slices

    // Short burst in slice0, silence afterwards in the file.
    juce::AudioBuffer<float> burst (2, 44100);
    burst.clear();
    for (int i = 0; i < 2000; ++i)
    {
        const float v = 0.8f * (float) std::sin (2.0 * kPi * 1000.0 * i / 44100.0);
        burst.setSample (0, i, v);
        burst.setSample (1, i, v);
    }
    check (loadBuf (p, burst, 44100.0, "burst.wav"), "burst fixture loads");

    setParam (p, P::pidRevMix, 0.0f);
    p.prepareToPlay (44100.0, 512);
    auto dry = render (p, 44100, { noteOn (0, 36) });
    check (rms (dry, 0, 20000, 10000) < 1e-6, "reverb mix 0: no tail after slice");

    setParam (p, P::pidRevMix, 80.0f);
    setParam (p, P::pidRevSize, 80.0f);
    setParam (p, P::pidRevDamp, 30.0f);
    p.prepareToPlay (44100.0, 512);
    auto wet = render (p, 44100, { noteOn (0, 36) });
    const double tailWet = rms (wet, 0, 20000, 10000);
    check (tailWet > 0.001, "reverb mix 80: audible tail after slice end");
    check (rms (wet, 0, 5000, 5000) > 0.005, "reverb tail present shortly after slice");

    // Size: larger room -> longer tail.
    setParam (p, P::pidRevSize, 5.0f);
    p.prepareToPlay (44100.0, 512);
    const double tailSmall = rms (render (p, 44100, { noteOn (0, 36) }), 0, 30000, 10000);
    setParam (p, P::pidRevSize, 95.0f);
    p.prepareToPlay (44100.0, 512);
    const double tailBig = rms (render (p, 44100, { noteOn (0, 36) }), 0, 30000, 10000);
    check (tailBig > tailSmall * 1.5, "reverb Size increases tail length");

    // Damping: more damping -> less HF in tail. Use a HF burst.
    juce::AudioBuffer<float> burstHf (2, 44100);
    burstHf.clear();
    for (int i = 0; i < 2000; ++i)
    {
        const float v = 0.8f * (float) std::sin (2.0 * kPi * 8000.0 * i / 44100.0);
        burstHf.setSample (0, i, v);
        burstHf.setSample (1, i, v);
    }
    loadBuf (p, burstHf, 44100.0, "bursthf.wav");
    setParam (p, P::pidRevSize, 80.0f);
    setParam (p, P::pidRevDamp, 0.0f);
    p.prepareToPlay (44100.0, 512);
    const double hfBright = goertzelAmp (render (p, 44100, { noteOn (0, 36) }), 0, 8000.0, 44100.0, 10000, 10000);
    setParam (p, P::pidRevDamp, 100.0f);
    p.prepareToPlay (44100.0, 512);
    const double hfDark = goertzelAmp (render (p, 44100, { noteOn (0, 36) }), 0, 8000.0, 44100.0, 10000, 10000);
    check (hfDark < hfBright * 0.7, "reverb Damping reduces HF tail");

    // Width: 0 -> mono tail (L==R), 100 -> decorrelated.
    loadBuf (p, burst, 44100.0, "burst.wav");
    setParam (p, P::pidRevDamp, 30.0f);
    setParam (p, P::pidRevWidth, 0.0f);
    p.prepareToPlay (44100.0, 512);
    auto monoTail = render (p, 44100, { noteOn (0, 36) });
    double diffMono = 0.0;
    for (int i = 10000; i < 30000; ++i)
        diffMono = juce::jmax (diffMono, (double) std::abs (monoTail.getSample (0, i) - monoTail.getSample (1, i)));
    setParam (p, P::pidRevWidth, 100.0f);
    p.prepareToPlay (44100.0, 512);
    auto wideTail = render (p, 44100, { noteOn (0, 36) });
    double diffWide = 0.0;
    for (int i = 10000; i < 30000; ++i)
        diffWide = juce::jmax (diffWide, (double) std::abs (wideTail.getSample (0, i) - wideTail.getSample (1, i)));
    check (diffWide > diffMono * 2.0, "reverb Width decorrelates tail (100 > 0)");
    setParam (p, P::pidRevMix, 0.0f);

    // Clipper.
    setParam (p, P::pidBpm, 60.0f);
    setParam (p, P::pidDivision, (float) gridslice::divWhole);
    loadBuf (p, sineBuf (1000.0, 0.9f, 88200, 44100.0), 44100.0, "clip.wav");
    setParam (p, P::pidGainDb, 12.0f); // pre-clip peak ~3.58
    setParam (p, P::pidClipAmt, 0.0f);
    p.prepareToPlay (44100.0, 512);
    const float peakOff = peakAbs (render (p, 22050, { noteOn (0, 36) }), 0, 5000, 10000);
    checkRange (peakOff, 3.4, 3.7, "clipper Amt0: peak passes unclipped (~3.58)");

    setParam (p, P::pidClipAmt, 100.0f);
    setParam (p, P::pidClipCeil, 0.0f);
    p.prepareToPlay (44100.0, 512);
    const float peakCeil0 = peakAbs (render (p, 22050, { noteOn (0, 36) }), 0, 5000, 10000);
    checkRange (peakCeil0, 0.9, 1.02, "clipper Amt100 Ceil0dB: peak bounded to ~1.0");

    setParam (p, P::pidClipCeil, -6.0f);
    p.prepareToPlay (44100.0, 512);
    const float peakCeil6 = peakAbs (render (p, 22050, { noteOn (0, 36) }), 0, 5000, 10000);
    checkRange (peakCeil6, 0.45, 0.52, "clipper Ceil-6dB: peak bounded to ~0.50");

    setParam (p, P::pidClipCeil, 0.0f);
    setParam (p, P::pidClipAmt, 50.0f);
    p.prepareToPlay (44100.0, 512);
    const float peak50 = peakAbs (render (p, 22050, { noteOn (0, 36) }), 0, 5000, 10000);
    check (peak50 < peakOff && peak50 < 1.1f, "clipper Amt50 bounds hot signal near ceiling");

    // Amount = drive: on a quiet signal more amount raises the level
    // toward the ceiling (tanh drive), 0 amount is a true bypass.
    setParam (p, P::pidGainDb, 0.0f);
    loadBuf (p, sineBuf (1000.0, 0.2f, 88200, 44100.0), 44100.0, "clipquiet.wav");
    setParam (p, P::pidClipAmt, 0.0f);
    p.prepareToPlay (44100.0, 512);
    const float quiet0 = peakAbs (render (p, 22050, { noteOn (0, 36) }), 0, 5000, 10000);
    setParam (p, P::pidClipAmt, 50.0f);
    p.prepareToPlay (44100.0, 512);
    const float quiet50 = peakAbs (render (p, 22050, { noteOn (0, 36) }), 0, 5000, 10000);
    setParam (p, P::pidClipAmt, 100.0f);
    p.prepareToPlay (44100.0, 512);
    const float quiet100 = peakAbs (render (p, 22050, { noteOn (0, 36) }), 0, 5000, 10000);
    checkNear (quiet0, 0.2, 0.01, "clipper Amt0: quiet signal untouched");
    check (quiet50 > quiet0 * 1.5f && quiet100 > quiet50 * 1.1f,
           "clipper Amount drives quiet signal up (100 > 50 > 0)");
    setParam (p, P::pidGainDb, 12.0f);
    loadBuf (p, sineBuf (1000.0, 0.9f, 88200, 44100.0), 44100.0, "clip.wav");

    // Soft knee: harmonics appear but output stays smooth/bounded.
    setParam (p, P::pidClipAmt, 100.0f);
    p.prepareToPlay (44100.0, 512);
    auto clipped = render (p, 44100, { noteOn (0, 36) });
    const double cFund = goertzelAmp (clipped, 0, 1000.0, 44100.0, 10000, 20000);
    const double c3rd = goertzelAmp (clipped, 0, 3000.0, 44100.0, 10000, 20000);
    check (dbRatio (c3rd, cFund) > -40.0, "clipper adds soft saturation harmonics");
    check (allFinite (clipped), "clipper output finite");
    setParam (p, P::pidClipAmt, 0.0f);
    setParam (p, P::pidGainDb, 0.0f);
}

//==============================================================================
// S10: LUFS meter

void testLufs()
{
    section ("S10 LUFS");
    P p;
    p.prepareToPlay (44100.0, 512);
    setParam (p, P::pidFadeMs, 0.0f);
    setParam (p, P::pidBpm, 30.0f);
    setParam (p, P::pidDivision, (float) gridslice::divWhole); // one very long slice

    render (p, 44100); // silence
    check (p.getLufsMomentary() <= -69.0f, "silence: Momentary at floor");
    check (p.getLufsShortTerm() <= -69.0f, "silence: Short-term at floor");
    check (p.getPeakDbfs() <= -69.0f, "silence: Peak at floor");

    // Stereo 1kHz sine, amplitude 0.5 -> Peak -6.02 dBFS.
    check (loadBuf (p, sineBuf (1000.0, 0.5f, 44100 * 6, 44100.0), 44100.0, "lufs.wav"), "LUFS fixture loads");
    render (p, 44100 * 4, { noteOn (0, 36) });
    checkNear (p.getPeakDbfs(), -6.02, 0.15, "Peak reads -6.02dB for 0.5 sine");
    checkRange (p.getLufsMomentary(), -7.5, -3.5, "Momentary LUFS in expected range (1kHz 0.5 stereo)");
    checkRange (p.getLufsShortTerm(), -7.5, -3.5, "Short-term LUFS in expected range");
    checkNear (p.getLufsMomentary(), p.getLufsShortTerm(), 0.6, "M ~= S for stationary signal");

    // Mono reads ~3dB lower than stereo for the same per-channel level.
    P pm;
    pm.prepareToPlay (44100.0, 512);
    setParam (pm, P::pidFadeMs, 0.0f);
    setParam (pm, P::pidBpm, 30.0f);
    setParam (pm, P::pidDivision, (float) gridslice::divWhole);
    loadBuf (pm, sineBuf (1000.0, 0.5f, 44100 * 6, 44100.0, 1), 44100.0, "lufsmono.wav");
    render (pm, 44100 * 4, { noteOn (0, 36) }, 512, 1);
    checkNear (p.getLufsShortTerm() - pm.getLufsShortTerm(), 3.0, 0.7, "stereo LUFS = mono + ~3dB");

    // Block-size independence: burst then silence; at t=2.5s the 3s
    // Short-term window must still contain the burst at any block size.
    auto burstTest = [] (int blockSize)
    {
        P q;
        q.prepareToPlay (44100.0, blockSize);
        setParam (q, P::pidFadeMs, 0.0f);
        setParam (q, P::pidBpm, 30.0f);
        setParam (q, P::pidDivision, (float) gridslice::divWhole);
        juce::AudioBuffer<float> b (2, 44100 * 4);
        b.clear();
        for (int i = 0; i < 22050; ++i)
        {
            const float v = 0.5f * (float) std::sin (2.0 * kPi * 1000.0 * i / 44100.0);
            b.setSample (0, i, v);
            b.setSample (1, i, v);
        }
        loadBuf (q, b, 44100.0, "lufsburst.wav");
        render (q, (int) (44100 * 2.5), { noteOn (0, 36) }, blockSize);
        return q.getLufsShortTerm();
    };
    const float s512 = burstTest (512);
    const float s64 = burstTest (64);
    check (s512 > -40.0f, "Short-term still sees 0.5s burst at t=2.5s (block 512)");
    checkNear (s64, s512, 1.0, "Short-term independent of block size (64 vs 512)");

    // Peak decays after signal stops (not latched forever).
    P pd;
    pd.prepareToPlay (44100.0, 512);
    setParam (pd, P::pidFadeMs, 0.0f);
    setParam (pd, P::pidBpm, 30.0f);
    setParam (pd, P::pidDivision, (float) gridslice::divWhole);
    loadBuf (pd, sineBuf (1000.0, 0.5f, 44100, 44100.0), 44100.0, "lufsdecay.wav");
    render (pd, 44100, { noteOn (0, 36) });
    const float peakHot = pd.getPeakDbfs();
    render (pd, 44100 * 2); // 2s silence (voice ended with the 1s slice)
    check (pd.getPeakDbfs() < peakHot - 5.0f, "Peak decays during silence");
}


//==============================================================================
// S11: export

bool readWavInfo (const juce::File& f, int& numSamples, int& numChans, int& bits, double& sr,
                  juce::AudioBuffer<float>* content = nullptr)
{
    juce::AudioFormatManager fm;
    fm.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> r (fm.createReaderFor (f));
    if (r == nullptr) return false;
    numSamples = (int) r->lengthInSamples;
    numChans = (int) r->numChannels;
    bits = (int) r->bitsPerSample;
    sr = r->sampleRate;
    if (content != nullptr)
    {
        content->setSize (numChans, numSamples);
        r->read (content, 0, numSamples, 0, true, true);
    }
    return true;
}

void testExport()
{
    section ("S11 export");
    P p;
    p.prepareToPlay (44100.0, 512);
    juce::String err;
    check (p.exportSlices (tmpFile ("exp_none"), err) == 0 && err.isNotEmpty(),
           "export with no sample fails with message");

    auto src = sliceDcBuf (3675, 12);
    check (loadBuf (p, src, 44100.0, "exp_src.wav"), "export fixture loads");
    setParam (p, P::pidBpm, 180.0f);
    setParam (p, P::pidDivision, (float) gridslice::divSixteenth);

    auto outDir = gOutDir.getChildFile ("export_basic");
    outDir.deleteRecursively();
    const int n = p.exportSlices (outDir, err);
    check (n == 12, "export returns 12 slices");
    check (outDir.getChildFile ("exp_src_001.wav").existsAsFile(), "dec file _001 exists");
    check (outDir.getChildFile ("exp_src_012.wav").existsAsFile(), "dec file _012 exists");
    check (outDir.getChildFile ("bms/01.wav").existsAsFile(), "bms 01.wav exists");
    check (outDir.getChildFile ("bms/0A.wav").existsAsFile(), "bms 0A.wav exists (slice 10)");
    check (outDir.getChildFile ("bms/0C.wav").existsAsFile(), "bms 0C.wav exists (slice 12)");

    int ns = 0, nc = 0, bits = 0;
    double sr = 0;
    juce::AudioBuffer<float> content;
    check (readWavInfo (outDir.getChildFile ("exp_src_005.wav"), ns, nc, bits, sr, &content),
           "exported slice readable");
    check (ns == 3675 && nc == 2 && bits == 24 && std::abs (sr - 44100.0) < 0.01,
           "exported slice: 3675 samples, stereo, 24bit, 44.1k");
    bool contentOk = true;
    for (int i = 0; i < ns; ++i)
        contentOk = contentOk && std::abs (content.getSample (0, i) - src.getSample (0, 4 * 3675 + i)) < 2e-6f;
    check (contentOk, "exported slice content matches source range (24bit quantisation)");

    auto mapText = outDir.getChildFile ("_map.txt").loadFileAsString();
    check (mapText.contains ("# bpm: 180.00") && mapText.contains ("division: 1/16")
               && mapText.contains ("rootNote: 36"),
           "_map.txt header has bpm/division/root");
    check (mapText.contains ("#WAV01 01.wav") && mapText.contains ("#WAV0C 0C.wav"),
           "_map.txt has #WAV definitions");
    check (mapText.contains ("note 47"), "_map.txt lists last note 47");

    // Partial last slice.
    {
        juce::AudioBuffer<float> longer (2, 44100 + 1000);
        longer.clear();
        for (int ch = 0; ch < 2; ++ch)
            for (int i = 0; i < 44100 + 1000; ++i)
                longer.setSample (ch, i, 0.3f);
        loadBuf (p, longer, 44100.0, "exp_long.wav");
        auto dir2 = gOutDir.getChildFile ("export_partial");
        dir2.deleteRecursively();
        check (p.exportSlices (dir2, err) == 13, "partial last slice counted (13)");
        check (readWavInfo (dir2.getChildFile ("exp_long_013.wav"), ns, nc, bits, sr) && ns == 1000,
               "last slice length = 1000 samples");
    }

    // Offset export.
    loadBuf (p, src, 44100.0, "exp_src.wav");
    setParam (p, P::pidOffsetMs, 100.0f);
    {
        auto dir3 = gOutDir.getChildFile ("export_offset");
        dir3.deleteRecursively();
        check (p.exportSlices (dir3, err) == 11, "offset export returns 11");
        juce::AudioBuffer<float> c0;
        readWavInfo (dir3.getChildFile ("exp_src_001.wav"), ns, nc, bits, sr, &c0);
        check (std::abs (c0.getSample (0, 0) - src.getSample (0, 4410)) < 2e-6f,
               "offset export starts at offset sample");
    }
    setParam (p, P::pidOffsetMs, 0.0f);

    // Export is dry: master chain + filter + gain must not leak in.
    setParam (p, P::pidGainDb, 12.0f);
    setParam (p, P::pidFilterType, 1.0f);
    setParam (p, P::pidCutoff, 300.0f);
    setParam (p, P::pidEqMode, 1.0f);
    setParam (p, P::pidEqLowGain, 15.0f);
    setParam (p, P::pidRevMix, 100.0f);
    setParam (p, P::pidClipAmt, 100.0f);
    setParam (p, P::pidClipCeil, -6.0f);
    {
        auto dir4 = gOutDir.getChildFile ("export_dry");
        dir4.deleteRecursively();
        check (p.exportSlices (dir4, err) == 12, "dry export returns 12");
        juce::AudioBuffer<float> c;
        readWavInfo (dir4.getChildFile ("exp_src_001.wav"), ns, nc, bits, sr, &c);
        bool dryOk = true;
        for (int i = 0; i < ns; ++i)
            dryOk = dryOk && std::abs (c.getSample (0, i) - src.getSample (0, i)) < 2e-6f;
        check (dryOk, "export stays dry with gain/filter/EQ/reverb/clipper maxed");
    }
    setParam (p, P::pidGainDb, 0.0f);
    setParam (p, P::pidFilterType, 0.0f);
    setParam (p, P::pidEqMode, 0.0f);
    setParam (p, P::pidEqLowGain, 0.0f);
    setParam (p, P::pidRevMix, 0.0f);
    setParam (p, P::pidClipAmt, 0.0f);

    // Nested output dir creation + re-export overwrites.
    {
        auto dir5 = gOutDir.getChildFile ("export_nested/a/b");
        dir5.deleteRecursively();
        gOutDir.getChildFile ("export_nested").deleteRecursively();
        check (p.exportSlices (dir5, err) == 12 && dir5.getChildFile ("_map.txt").existsAsFile(),
               "nested output dir created");
        setParam (p, P::pidBpm, 90.0f);
        check (p.exportSlices (dir5, err) == 6, "re-export at BPM90 returns 6");
        check (dir5.getChildFile ("exp_src_006.wav").existsAsFile(), "re-export files present");
        setParam (p, P::pidBpm, 180.0f);
    }

    // Zero slices (offset beyond end).
    setParam (p, P::pidOffsetMs, 2000.0f);
    err.clear();
    check (p.exportSlices (tmpFile ("exp_zero"), err) == 0 && err.isNotEmpty(),
           "export with 0 slices fails with message");
    setParam (p, P::pidOffsetMs, 0.0f);

    // Output path is an existing file -> error, no crash.
    {
        auto filePath = tmpFile ("exp_file_path");
        filePath.replaceWithText ("x");
        err.clear();
        check (p.exportSlices (filePath, err) == 0, "export onto a file path fails cleanly");
    }

    // >1295 slices: BMS names must not silently collide/overwrite.
    {
        P big;
        big.prepareToPlay (44100.0, 512);
        // 20 seconds at BPM300/1/64 (551.25 samples) = 1600 slices.
        loadBuf (big, dcBuf (0.2f, 44100 * 20), 44100.0, "big.wav");
        setParam (big, P::pidBpm, 300.0f);
        setParam (big, P::pidDivision, (float) gridslice::divSixtyFourth);
        check (big.currentNumSlices() == 1600, "1600-slice fixture");
        auto dirBig = gOutDir.getChildFile ("export_big");
        dirBig.deleteRecursively();
        juce::String bigErr;
        const int bn = big.exportSlices (dirBig, bigErr);
        check (bn == 1600, "big export returns 1600");
        check (dirBig.getChildFile ("big_1000.wav").existsAsFile(), "4-digit dec name at slice 1000");
        const int bmsCount = dirBig.getChildFile ("bms").findChildFiles (juce::File::findFiles, false).size();
        check (bmsCount == 1295, "bms/ capped at 1295 unique files (ZZ limit, no overwrite)");
        auto bigMap = dirBig.getChildFile ("_map.txt").loadFileAsString();
        int zzLines = 0;
        for (auto& line : juce::StringArray::fromLines (bigMap))
            if (line.startsWith ("#WAVZZ"))
                ++zzLines;
        check (zzLines == 1, "map has exactly one #WAVZZ line (no duplicates)");
        check (bigMap.containsIgnoreCase ("1295") || bigMap.containsIgnoreCase ("warning")
                   || bigMap.containsIgnoreCase ("exceed"),
               "map warns about BMS 1295 limit");
    }

    // Mono + 48k export preserves format.
    {
        P pm;
        pm.prepareToPlay (44100.0, 512);
        loadBuf (pm, dcBuf (0.3f, 48000, 1), 48000.0, "mono48exp.wav");
        setParam (pm, P::pidBpm, 120.0f);
        setParam (pm, P::pidDivision, (float) gridslice::divSixteenth);
        auto dirM = gOutDir.getChildFile ("export_mono48");
        dirM.deleteRecursively();
        check (pm.exportSlices (dirM, err) == 8, "mono48 export returns 8");
        check (readWavInfo (dirM.getChildFile ("mono48exp_001.wav"), ns, nc, bits, sr)
                   && ns == 6000 && nc == 1 && std::abs (sr - 48000.0) < 0.01,
               "mono48 slice: 6000 samples, mono, 48k preserved");
    }
}

//==============================================================================
// S12: state save/restore

void testState()
{
    section ("S12 state");
    P p;
    p.prepareToPlay (44100.0, 512);
    loadBuf (p, sliceDcBuf (3675, 12), 44100.0, "state_src.wav");

    setParam (p, P::pidBpm, 123.4f);
    setParam (p, P::pidDivision, (float) gridslice::divEighthT);
    setParam (p, P::pidRootNote, 48.0f);
    setParam (p, P::pidPlayMode, 1.0f);
    setParam (p, P::pidFilterType, 3.0f);
    setParam (p, P::pidCutoff, 777.0f);
    setParam (p, P::pidResonance, 3.3f);
    setParam (p, P::pidGainDb, -5.0f);
    setParam (p, P::pidSkin, 2.0f);
    setParam (p, P::pidAttack, 111.0f);
    setParam (p, P::pidDecay, 222.0f);
    setParam (p, P::pidSustain, 33.0f);
    setParam (p, P::pidRelease, 444.0f);
    setParam (p, P::pidUiColor, 3.0f);
    setParam (p, P::pidBgAspect, 2.0f);
    setParam (p, P::pidSensitivity, 3.0f);
    setParam (p, P::pidEqMode, 2.0f);
    setParam (p, P::pidIsoLow, -20.0f);
    setParam (p, P::pidIsoMid, 3.0f);
    setParam (p, P::pidIsoHigh, -50.0f);
    setParam (p, P::pidRevMix, 55.0f);
    setParam (p, P::pidRevSize, 66.0f);
    setParam (p, P::pidRevDamp, 77.0f);
    setParam (p, P::pidRevWidth, 44.0f);
    setParam (p, P::pidClipCeil, -3.0f);
    setParam (p, P::pidClipAmt, 66.0f);
    setParam (p, P::pidOffsetMs, 250.0f);
    setParam (p, P::pidFadeMs, 7.0f);
    setParam (p, P::pidImgOpacity, 0.9f);
    setParam (p, P::pidSyncHost, 1.0f);
    setParam (p, P::pidEqLowGain, 5.0f);
    setParam (p, P::pidEqMidFreq, 2500.0f);

    juce::MemoryBlock state;
    p.getStateInformation (state);
    check (state.getSize() > 0, "state serialises to non-empty block");

    P q;
    q.prepareToPlay (44100.0, 512);
    q.setStateInformation (state.getData(), (int) state.getSize());
    const char* ids[] = { P::pidBpm, P::pidDivision, P::pidRootNote, P::pidPlayMode, P::pidFilterType,
                          P::pidCutoff, P::pidResonance, P::pidGainDb, P::pidSkin, P::pidAttack,
                          P::pidDecay, P::pidSustain, P::pidRelease, P::pidUiColor, P::pidBgAspect,
                          P::pidSensitivity, P::pidEqMode, P::pidIsoLow, P::pidIsoMid, P::pidIsoHigh,
                          P::pidRevMix, P::pidRevSize, P::pidRevDamp, P::pidRevWidth, P::pidClipCeil,
                          P::pidClipAmt, P::pidOffsetMs, P::pidFadeMs, P::pidImgOpacity, P::pidSyncHost,
                          P::pidEqLowGain, P::pidEqMidFreq };
    bool allMatch = true;
    for (auto* id : ids)
        allMatch = allMatch && std::abs (getParam (p, id) - getParam (q, id)) < 0.6f;
    check (allMatch, "all parameters round-trip through state");
    check (q.currentSample() != nullptr && q.currentSample()->name == "state_src.wav",
           "sample reloaded from state path");
    check (q.currentNumSlices() == p.currentNumSlices(), "slice count matches after restore");

    // Restored processor actually plays the restored slice mapping.
    setParam (q, P::pidSyncHost, 0.0f);
    setParam (q, P::pidOffsetMs, 0.0f);
    setParam (q, P::pidBpm, 180.0f);
    setParam (q, P::pidDivision, (float) gridslice::divSixteenth);
    setParam (q, P::pidAttack, 0.0f);
    setParam (q, P::pidDecay, 0.0f);
    setParam (q, P::pidSustain, 100.0f);
    setParam (q, P::pidRelease, 0.0f);
    setParam (q, P::pidFadeMs, 0.0f);
    setParam (q, P::pidFilterType, 0.0f);
    setParam (q, P::pidEqMode, 0.0f);
    setParam (q, P::pidEqLowGain, 0.0f);
    setParam (q, P::pidEqMidGain, 0.0f);
    setParam (q, P::pidEqHighGain, 0.0f);
    setParam (q, P::pidRevMix, 0.0f);
    setParam (q, P::pidClipAmt, 0.0f);
    setParam (q, P::pidGainDb, 0.0f);
    setParam (q, P::pidRootNote, 36.0f);
    checkNear (meanVal (render (q, 3675, { noteOn (0, 47) }), 0, 1000, 1000), 0.60, 0.01,
               "restored instance plays correctly");

    // Corrupt state: no crash, processor keeps working.
    const char garbage[] = "not a state block at all";
    q.setStateInformation (garbage, (int) sizeof (garbage));
    check (true, "corrupt state data does not crash");
    q.setStateInformation (nullptr, 0);
    check (true, "empty state data does not crash");

    // State whose sample file was deleted: params restore, sample absent.
    {
        P a;
        a.prepareToPlay (44100.0, 512);
        auto f = tmpFile ("gone_src.wav");
        writeWav (f, dcBuf (0.5f, 44100), 44100.0);
        a.loadSample (f);
        setParam (a, P::pidBpm, 99.0f);
        juce::MemoryBlock s2;
        a.getStateInformation (s2);
        f.deleteFile();
        P b;
        b.prepareToPlay (44100.0, 512);
        b.setStateInformation (s2.getData(), (int) s2.getSize());
        checkNear (getParam (b, P::pidBpm), 99.0, 0.2, "missing sample: params still restore");
        check (b.currentSample() == nullptr, "missing sample: no sample, no crash");
        check (peakAbs (render (b, 2048, { noteOn (0, 36) }), 0, 0, 2048) < 1e-6f,
               "missing sample: renders silence");
    }

    // State with no sample round-trips.
    {
        P a;
        a.prepareToPlay (44100.0, 512);
        setParam (a, P::pidBpm, 77.0f);
        juce::MemoryBlock s3;
        a.getStateInformation (s3);
        P b;
        b.prepareToPlay (44100.0, 512);
        b.setStateInformation (s3.getData(), (int) s3.getSize());
        checkNear (getParam (b, P::pidBpm), 77.0, 0.2, "no-sample state round-trips");
    }
}

//==============================================================================
// S13: buses, prepare variations, robustness fuzz, performance

void testRobustness()
{
    section ("S13 robustness");
    P p;
    check (p.isBusesLayoutSupported ({ {}, { juce::AudioChannelSet::stereo() } }), "stereo out supported");
    check (p.isBusesLayoutSupported ({ {}, { juce::AudioChannelSet::mono() } }), "mono out supported");
    check (! p.isBusesLayoutSupported ({ {}, { juce::AudioChannelSet::create5point1() } }), "5.1 out rejected");

    loadBuf (p, sliceToneBuf (3675, 12, 44100.0, 200.0, 100.0), 44100.0, "robust.wav");

    for (double sr : { 22050.0, 44100.0, 48000.0, 96000.0, 192000.0 })
    {
        p.prepareToPlay (sr, 512);
        auto out = render (p, 4096, { noteOn (0, 40) });
        check (allFinite (out) && rms (out, 0, 1000, 2000) > 0.01,
               ("plays at host SR " + juce::String (sr, 0)).toRawUTF8());
    }
    for (int bs : { 16, 32, 64, 128, 256, 1024, 2048, 4096, 8192 })
    {
        p.prepareToPlay (44100.0, bs);
        auto out = render (p, 8192, { noteOn (0, 40), noteOn (3000, 45) }, bs);
        check (allFinite (out) && rms (out, 0, 500, 2000) > 0.01,
               ("plays with block size " + juce::String (bs)).toRawUTF8());
    }
    // Block larger than the prepared size (host misbehaviour) must not crash.
    p.prepareToPlay (44100.0, 512);
    {
        juce::AudioBuffer<float> big (2, 16384);
        juce::MidiBuffer midi;
        midi.addEvent (juce::MidiMessage::noteOn (1, 40, 1.0f), 0);
        p.processBlock (big, midi);
        check (allFinite (big), "oversized block after prepare: finite, no crash");
    }
    // Zero-length block.
    {
        juce::AudioBuffer<float> zero (2, 0);
        juce::MidiBuffer midi;
        p.processBlock (zero, midi);
        check (true, "zero-length block: no crash");
    }
    // releaseResources then re-prepare.
    p.releaseResources();
    p.prepareToPlay (44100.0, 512);
    check (rms (render (p, 4096, { noteOn (0, 40) }), 0, 500, 2000) > 0.01,
           "plays after releaseResources + re-prepare");

    // Mono output bus.
    {
        auto out = render (p, 4096, { noteOn (0, 40) }, 512, 1);
        check (allFinite (out) && rms (out, 0, 500, 2000) > 0.01, "mono output bus renders");
    }

    // Parameter/MIDI fuzz: output must always be finite and bounded.
    {
        std::mt19937 rng (12345);
        auto rnd = [&] (float lo, float hi) { return std::uniform_real_distribution<float> (lo, hi) (rng); };
        bool finite = true;
        float maxPeak = 0.0f;
        p.prepareToPlay (44100.0, 512);
        for (int iter = 0; iter < 200; ++iter)
        {
            setParam (p, P::pidBpm, rnd (30.0f, 300.0f));
            setParam (p, P::pidDivision, rnd (0.0f, 8.0f));
            setParam (p, P::pidRootNote, rnd (0.0f, 84.0f));
            setParam (p, P::pidPlayMode, rnd (0.0f, 1.0f));
            setParam (p, P::pidFadeMs, rnd (0.0f, 20.0f));
            setParam (p, P::pidFilterType, rnd (0.0f, 3.0f));
            setParam (p, P::pidCutoff, rnd (20.0f, 18000.0f));
            setParam (p, P::pidResonance, rnd (0.3f, 8.0f));
            setParam (p, P::pidGainDb, rnd (-24.0f, 12.0f));
            setParam (p, P::pidAttack, rnd (0.0f, 2000.0f));
            setParam (p, P::pidDecay, rnd (0.0f, 2000.0f));
            setParam (p, P::pidSustain, rnd (0.0f, 100.0f));
            setParam (p, P::pidRelease, rnd (0.0f, 2000.0f));
            setParam (p, P::pidEqMode, rnd (0.0f, 2.0f));
            setParam (p, P::pidEqLowGain, rnd (-15.0f, 15.0f));
            setParam (p, P::pidEqMidGain, rnd (-15.0f, 15.0f));
            setParam (p, P::pidEqHighGain, rnd (-15.0f, 15.0f));
            setParam (p, P::pidIsoLow, rnd (-50.0f, 6.0f));
            setParam (p, P::pidIsoMid, rnd (-50.0f, 6.0f));
            setParam (p, P::pidIsoHigh, rnd (-50.0f, 6.0f));
            setParam (p, P::pidRevMix, rnd (0.0f, 100.0f));
            setParam (p, P::pidRevSize, rnd (0.0f, 100.0f));
            setParam (p, P::pidRevDamp, rnd (0.0f, 100.0f));
            setParam (p, P::pidRevWidth, rnd (0.0f, 100.0f));
            setParam (p, P::pidClipCeil, rnd (-6.0f, 0.0f));
            setParam (p, P::pidClipAmt, rnd (0.0f, 100.0f));
            std::vector<MidiEventSpec> ev;
            for (int k = 0; k < 8; ++k)
            {
                const int pos = (int) rnd (0.0f, 8000.0f);
                const int note = (int) rnd (0.0f, 127.0f);
                ev.push_back (rnd (0.0f, 1.0f) > 0.3f ? noteOn (pos, note, rnd (0.05f, 1.0f))
                                                       : noteOff (pos, note));
            }
            auto out = render (p, 8192, ev, 512);
            finite = finite && allFinite (out);
            maxPeak = juce::jmax (maxPeak, peakAbs (out, 0, 0, 8192));
        }
        check (finite, "200-iteration parameter/MIDI fuzz: always finite");
        check (maxPeak < 1000.0f, "fuzz output bounded (no runaway feedback)");
        std::printf ("INFO fuzz max peak %.3f\n", (double) maxPeak);
    }

    // Performance: 10 seconds of dense playback must render far faster
    // than realtime on this machine.
    {
        P perf;
        perf.prepareToPlay (44100.0, 512);
        loadBuf (perf, sliceToneBuf (3675, 40, 44100.0, 150.0, 40.0), 44100.0, "perf.wav");
        setParam (perf, P::pidFilterType, 3.0f);
        setParam (perf, P::pidEqMode, 1.0f);
        setParam (perf, P::pidRevMix, 50.0f);
        setParam (perf, P::pidClipAmt, 50.0f);
        std::vector<MidiEventSpec> ev;
        for (int i = 0; i < 200; ++i)
            ev.push_back (noteOn (i * 2205, 36 + (i % 40), 0.7f));
        const auto t0 = juce::Time::getMillisecondCounterHiRes();
        auto out = render (perf, 441000, ev, 512);
        const double elapsed = juce::Time::getMillisecondCounterHiRes() - t0;
        check (allFinite (out), "perf render finite");
        check (elapsed < 5000.0, "10s dense render < 5s wall (faster than realtime)");
        std::printf ("INFO 10s render took %.1f ms (%.2fx realtime)\n", elapsed, 10000.0 / elapsed);
    }
}


//==============================================================================
// S14: editor GUI

template <typename T>
void findComponents (juce::Component& root, std::vector<T*>& out)
{
    for (auto* c : root.getChildren())
    {
        if (auto* t = dynamic_cast<T*> (c))
            out.push_back (t);
        findComponents<T> (*c, out);
    }
}

juce::ComboBox* findComboByFirstItem (juce::Component& root, const juce::String& firstItem)
{
    std::vector<juce::ComboBox*> combos;
    findComponents<juce::ComboBox> (root, combos);
    for (auto* c : combos)
        if (c->getNumItems() > 0 && c->getItemText (0) == firstItem)
            return c;
    return nullptr;
}

juce::Slider* findSliderByRange (juce::Component& root, double lo, double hi)
{
    std::vector<juce::Slider*> sliders;
    findComponents<juce::Slider> (root, sliders);
    for (auto* s : sliders)
        if (std::abs (s->getMinimum() - lo) < 0.01 && std::abs (s->getMaximum() - hi) < 0.01)
            return s;
    return nullptr;
}

juce::TextButton* findButton (juce::Component& root, const juce::String& text)
{
    std::vector<juce::TextButton*> buttons;
    findComponents<juce::TextButton> (root, buttons);
    for (auto* b : buttons)
        if (b->getButtonText() == text)
            return b;
    return nullptr;
}

juce::String findLabelContaining (juce::Component& root, const juce::String& needle)
{
    std::vector<juce::Label*> labels;
    findComponents<juce::Label> (root, labels);
    for (auto* l : labels)
        if (l->getText().contains (needle))
            return l->getText();
    return {};
}

bool savePng (const juce::Image& img, const juce::File& f)
{
    f.deleteFile();
    juce::PNGImageFormat png;
    std::unique_ptr<juce::FileOutputStream> stream (f.createOutputStream());
    return stream != nullptr && png.writeImageToStream (img, *stream);
}

double imageMeanAbsDiff (const juce::Image& a, const juce::Image& b)
{
    if (! a.isValid() || ! b.isValid() || a.getWidth() != b.getWidth() || a.getHeight() != b.getHeight())
        return 1e9;
    double sum = 0.0;
    long long count = 0;
    for (int y = 0; y < a.getHeight(); y += 3)
        for (int x = 0; x < a.getWidth(); x += 3)
        {
            const auto pa = a.getPixelAt (x, y);
            const auto pb = b.getPixelAt (x, y);
            sum += std::abs ((int) pa.getRed() - (int) pb.getRed())
                   + std::abs ((int) pa.getGreen() - (int) pb.getGreen())
                   + std::abs ((int) pa.getBlue() - (int) pb.getBlue());
            ++count;
        }
    return count > 0 ? sum / (double) count : 0.0;
}

double imageStdDev (const juce::Image& img)
{
    double mean = 0.0;
    long long count = 0;
    for (int y = 0; y < img.getHeight(); y += 2)
        for (int x = 0; x < img.getWidth(); x += 2)
        {
            mean += img.getPixelAt (x, y).getBrightness();
            ++count;
        }
    mean /= (double) count;
    double var = 0.0;
    for (int y = 0; y < img.getHeight(); y += 2)
        for (int x = 0; x < img.getWidth(); x += 2)
        {
            const double d = img.getPixelAt (x, y).getBrightness() - mean;
            var += d * d;
        }
    return std::sqrt (var / (double) count);
}

void testEditor()
{
    section ("S14 editor GUI");
    P p;
    p.prepareToPlay (44100.0, 512);

    std::unique_ptr<juce::AudioProcessorEditor> editor (p.createEditor());
    check (editor != nullptr, "createEditor returns an editor");
    if (editor == nullptr)
        return;
    // Put the editor on the desktop like a host would (also warms up
    // the X11 peer/atom setup before any dialog is created). Skipped
    // on headless CI runners with no display (JUCE peer creation
    // segfaults there); component-level tests still run.
    const bool hasDisplay = ! juce::Desktop::getInstance().getDisplays().displays.isEmpty();
    if (hasDisplay)
    {
        editor->addToDesktop (juce::ComponentPeer::windowIsResizable);
        editor->setVisible (true);
        pumpMessages (300);
    }
    else
    {
        std::printf ("INFO no display: peer-dependent GUI checks skipped\n");
    }
    check (editor->getWidth() == 1000 && editor->getHeight() == 900, "default editor size 1000x900");
    if (auto* cons = editor->getConstrainer())
    {
        check (cons->getMinimumWidth() == 820 && cons->getMinimumHeight() == 840
                   && cons->getMaximumWidth() == 1600 && cons->getMaximumHeight() == 1300,
               "resize limits 820x840 .. 1600x1300");
    }
    else
    {
        check (false, "editor has a constrainer");
    }

    std::vector<juce::Slider*> sliders;
    findComponents<juce::Slider> (*editor, sliders);
    std::vector<juce::ComboBox*> combos;
    findComponents<juce::ComboBox> (*editor, combos);
    check ((int) combos.size() == 8, "8 combo boxes (division/play/filter/skin/colour/aspect/sensitivity/EQmode)");
    check ((int) sliders.size() == 27, "27 sliders (incl. Reverb Width)");
    check (findButton (*editor, "Load Sample...") != nullptr, "Load Sample button exists");
    check (findButton (*editor, "Export Slices...") != nullptr, "Export button exists");
    check (findButton (*editor, "Tutorial") != nullptr, "Tutorial button exists");

    auto snap0 = editor->createComponentSnapshot (editor->getLocalBounds());
    check (snap0.isValid() && imageStdDev (snap0) > 0.02, "no-sample editor paints non-blank");
    savePng (snap0, gOutDir.getChildFile ("screenshots/editor_nosample.png"));
    check (findLabelContaining (*editor, "(no sample)").isNotEmpty(), "file label shows (no sample)");

    // Load a sample, check labels + waveform.
    check (loadBuf (p, sliceDcBuf (3675, 12), 44100.0, "gui_src.wav"), "GUI fixture loads");
    setParam (p, P::pidFadeMs, 0.0f);
    pumpMessages (250);
    check (findLabelContaining (*editor, "gui_src.wav").isNotEmpty(), "file label shows sample name");
    check (findLabelContaining (*editor, "slices: 12").isNotEmpty(), "info label shows 12 slices");
    check (findLabelContaining (*editor, "3675 samples").isNotEmpty(), "info label shows slice length");

    std::vector<WaveformView*> waves;
    findComponents<WaveformView> (*editor, waves);
    check (waves.size() == 1, "one waveform view");
    auto* wave = waves.empty() ? nullptr : waves[0];
    if (wave != nullptr)
    {
        check (wave->getWidth() > 500 && wave->getHeight() >= 140, "waveform has usable size");
        auto snap1 = editor->createComponentSnapshot (editor->getLocalBounds());
        savePng (snap1, gOutDir.getChildFile ("screenshots/editor_loaded.png"));
        check (imageMeanAbsDiff (snap0, snap1) > 0.5, "waveform paint changes after load");

        // Drag & drop interest + drop.
        check (wave->isInterestedInFileDrag ({ "/tmp/a.wav" }), "drag: .wav accepted");
        check (wave->isInterestedInFileDrag ({ "/tmp/a.FLAC" }), "drag: .FLAC accepted (case-insensitive)");
        check (! wave->isInterestedInFileDrag ({ "/tmp/a.txt" }), "drag: .txt rejected");
        check (wave->isInterestedInFileDrag ({ "/tmp/a.txt", "/tmp/b.mp3" }), "drag: mixed with mp3 accepted");
        auto dropFile = tmpFile ("dropped.wav");
        writeWav (dropFile, dcBuf (0.5f, 44100), 44100.0);
        wave->filesDropped ({ dropFile.getFullPathName() }, 0, 0);
        check (p.currentSample() != nullptr && p.currentSample()->name == "dropped.wav",
               "filesDropped loads the sample");
        loadBuf (p, sliceDcBuf (3675, 12), 44100.0, "gui_src.wav");
        pumpMessages (150);

        // Waveform click -> audition slice 5.
        const float fracX = (float) (5 * 3675 + 1800) / 44100.0f;
        const juce::Point<float> pos (fracX * (float) wave->getWidth(), (float) wave->getHeight() * 0.5f);
        juce::MouseEvent ev (juce::Desktop::getInstance().getMainMouseSource(), pos,
                             juce::ModifierKeys(), 1.0f, 0.0f, 0.0f, 0.0f, 0.0f,
                             wave, wave, juce::Time::getCurrentTime(), pos,
                             juce::Time::getCurrentTime(), 1, false);
        wave->mouseDown (ev);
        check (wave->selectedSlice == 5, "waveform click selects slice 5");
        auto outAud = render (p, 3675);
        checkNear (meanVal (outAud, 0, 1000, 1000), 0.30, 0.01, "waveform click auditions slice 5");
        pumpMessages (150);
        check (findLabelContaining (*editor, "selected slice 6").isNotEmpty(),
               "info label shows selected slice 6");
    }

    // Slider <-> parameter attachments (both directions).
    auto* bpmSlider = findSliderByRange (*editor, 30.0, 300.0);
    check (bpmSlider != nullptr, "BPM slider found by range");
    if (bpmSlider != nullptr)
    {
        bpmSlider->setValue (200.0, juce::sendNotificationSync);
        checkNear (getParam (p, P::pidBpm), 200.0, 0.5, "BPM slider drives parameter");
        setParam (p, P::pidBpm, 150.0f);
        pumpMessages (200);
        checkNear (bpmSlider->getValue(), 150.0, 0.5, "parameter drives BPM slider");
        setParam (p, P::pidBpm, 180.0f);
        pumpMessages (100);
    }
    auto* divCombo = findComboByFirstItem (*editor, "1/1");
    check (divCombo != nullptr, "division combo found");
    if (divCombo != nullptr)
    {
        divCombo->setSelectedId (3, juce::sendNotificationSync); // 1/4
        pumpMessages (200);
        checkNear (getParam (p, P::pidDivision), 2.0, 0.01, "division combo drives parameter");
        setParam (p, P::pidDivision, (float) gridslice::divSixteenth);
        pumpMessages (200);
        check (divCombo->getSelectedId() == 6, "parameter drives division combo");
    }

    // EQ visibility switching (GUI path + host-automation path).
    auto countVisibleSliders = [&]
    {
        int c = 0;
        for (auto* s : sliders)
            if (s->isVisible())
                ++c;
        return c;
    };
    const int visDigital = countVisibleSliders();
    setParam (p, P::pidEqMode, 2.0f); // ISO via host automation
    pumpMessages (400);
    const int visIso = countVisibleSliders();
    check (visDigital - visIso == 3, "ISO mode swaps EQ sliders for ISO sliders (host path)");
    auto snapIso = editor->createComponentSnapshot (editor->getLocalBounds());
    savePng (snapIso, gOutDir.getChildFile ("screenshots/editor_iso.png"));
    setParam (p, P::pidEqMode, 0.0f);
    pumpMessages (400);
    check (countVisibleSliders() == visDigital, "Digital mode restores EQ sliders");

    // Sensitivity via host automation must reach the sliders.
    setParam (p, P::pidSensitivity, 3.0f); // Very High = 70px
    pumpMessages (400);
    check (bpmSlider != nullptr && bpmSlider->getMouseDragSensitivity() == 70,
           "sensitivity Very High applies 70px drag (host path)");
    setParam (p, P::pidSensitivity, 0.0f); // Low = 420px
    pumpMessages (400);
    check (bpmSlider != nullptr && bpmSlider->getMouseDragSensitivity() == 420,
           "sensitivity Low applies 420px drag (host path)");
    setParam (p, P::pidSensitivity, 1.0f);
    pumpMessages (200);

    // Colour-vision palette via host automation.
    if (wave != nullptr)
    {
        setParam (p, P::pidUiColor, 2.0f);
        pumpMessages (400);
            check (wave->pal.accent1 == uiPalette (2).accent1, "palette D-type applies (host path)");
        auto snapPal = editor->createComponentSnapshot (editor->getLocalBounds());
        savePng (snapPal, gOutDir.getChildFile ("screenshots/editor_palette_d.png"));
        check (imageMeanAbsDiff (snapPal, snapIso) > 0.2, "palette change repaints UI");
        setParam (p, P::pidUiColor, 0.0f);
        pumpMessages (300);
        check (wave->pal.accent1 == uiPalette (0).accent1, "palette Normal restored");
    }
    check (uiPalette (99).accent1 == uiPalette (3).accent1 && uiPalette (-5).accent1 == uiPalette (0).accent1,
           "uiPalette index clamps");

    // Skins: each selection paints differently.
    {
        std::vector<juce::Image> skinSnaps;
        for (int skin = 0; skin < 4; ++skin)
        {
            setParam (p, P::pidSkin, (float) skin);
            pumpMessages (300);
            auto snap = editor->createComponentSnapshot (editor->getLocalBounds());
            skinSnaps.push_back (snap);
            savePng (snap, gOutDir.getChildFile ("screenshots/editor_skin" + juce::String (skin) + ".png"));
        }
        std::printf ("INFO skin diffs: 0v1=%.3f 0v2=%.3f 0v3=%.3f\n",
                     imageMeanAbsDiff (skinSnaps[0], skinSnaps[1]),
                     imageMeanAbsDiff (skinSnaps[0], skinSnaps[2]),
                     imageMeanAbsDiff (skinSnaps[0], skinSnaps[3]));
        check (imageMeanAbsDiff (skinSnaps[0], skinSnaps[1]) > 0.05, "skin Bloom vs Sky differ");
        check (imageMeanAbsDiff (skinSnaps[0], skinSnaps[2]) > 0.05, "skin Bloom vs Iridescent differ");
        check (imageMeanAbsDiff (skinSnaps[0], skinSnaps[3]) > 0.05, "skin Bloom vs None differ");
        setParam (p, P::pidSkin, 0.0f);
        pumpMessages (200);
    }

    // Img opacity changes the painted background.
    {
        setParam (p, P::pidImgOpacity, 0.0f);
        pumpMessages (200);
        auto snapOp0 = editor->createComponentSnapshot (editor->getLocalBounds());
        setParam (p, P::pidImgOpacity, 1.0f);
        pumpMessages (200);
        auto snapOp1 = editor->createComponentSnapshot (editor->getLocalBounds());
        check (imageMeanAbsDiff (snapOp0, snapOp1) > 0.3, "Img Opacity 0 vs 1 changes background");
        setParam (p, P::pidImgOpacity, 0.35f);
        pumpMessages (150);
    }

    // LUFS label follows the meter.
    {
        loadBuf (p, sineBuf (1000.0, 0.5f, 44100 * 2, 44100.0), 44100.0, "gui_lufs.wav");
        setParam (p, P::pidBpm, 30.0f);
        setParam (p, P::pidDivision, (float) gridslice::divWhole);
        render (p, 44100, { noteOn (0, 36) });
        pumpMessages (400);
        const auto lufsText = findLabelContaining (*editor, "LUFS");
        check (lufsText.contains ("Peak -6"), "LUFS label shows Peak -6.x after loud render");
        setParam (p, P::pidBpm, 180.0f);
        setParam (p, P::pidDivision, (float) gridslice::divSixteenth);
        loadBuf (p, sliceDcBuf (3675, 12), 44100.0, "gui_src.wav");
        pumpMessages (150);
    }

    // Layout: all direct children inside bounds at min/default/max sizes.
    for (auto size : { juce::Point<int> (820, 840), juce::Point<int> (1000, 900), juce::Point<int> (1600, 1300) })
    {
        editor->setSize (size.x, size.y);
        pumpMessages (50);
        bool inside = true;
        for (auto* c : editor->getChildren())
        {
            const auto b = c->getBounds();
            inside = inside && b.getX() >= 0 && b.getY() >= 0
                     && b.getRight() <= size.x && b.getBottom() <= size.y;
        }
        check (inside, ("all controls inside editor at " + juce::String (size.x) + "x" + juce::String (size.y)).toRawUTF8());
        auto snap = editor->createComponentSnapshot (editor->getLocalBounds());
        savePng (snap, gOutDir.getChildFile ("screenshots/editor_" + juce::String (size.x) + "x" + juce::String (size.y) + ".png"));
    }
    editor->setSize (1000, 900);

    // Tutorial dialog.
    if (auto* tut = findButton (*editor, "Tutorial"))
    {
        check (tut->onClick != nullptr, "Tutorial button has onClick wired");
        if (! hasDisplay)
        {
            std::printf ("INFO tutorial dialog check skipped (no display)\n");
        }
        else
        {
        tut->onClick();
        pumpMessages (600);
        juce::DialogWindow* found = nullptr;
        for (int i = 0; i < juce::Desktop::getInstance().getNumComponents(); ++i)
            if (auto* dw = dynamic_cast<juce::DialogWindow*> (juce::Desktop::getInstance().getComponent (i)))
                if (dw->getName().contains ("Tutorial"))
                    found = dw;
        check (found != nullptr, "Tutorial button opens tutorial dialog");
        if (found != nullptr)
        {
            auto snapTut = found->createComponentSnapshot (found->getLocalBounds());
            savePng (snapTut, gOutDir.getChildFile ("screenshots/tutorial.png"));
            found->closeButtonPressed();
            pumpMessages (200);
        }
        }
    }

    // Export with no sample shows a warning (fresh editor/processor).
    if (! hasDisplay)
    {
        std::printf ("INFO export-alert / load-chooser checks skipped (no display)\n");
    }
    else
    {
        P p2;
        p2.prepareToPlay (44100.0, 512);
        std::unique_ptr<juce::AudioProcessorEditor> ed2 (p2.createEditor());
        if (auto* exp = findButton (*ed2, "Export Slices..."))
        {
            check (exp->onClick != nullptr, "Export button has onClick wired");
            // The alert runs a modal loop; close it from a timer so the
            // test thread is not blocked inside the modal loop.
            struct AlertCloser final : public juce::Timer
            {
                bool sawAlert = false;
                void timerCallback() override
                {
                    for (int i = 0; i < juce::Desktop::getInstance().getNumComponents(); ++i)
                        if (auto* aw = dynamic_cast<juce::AlertWindow*> (juce::Desktop::getInstance().getComponent (i)))
                        {
                            sawAlert = true;
                            if (auto* ok = findButton (*aw, "OK"))
                            {
                                if (ok->onClick != nullptr)
                                    ok->onClick();
                                else
                                    ok->triggerClick();
                            }
                            stopTimer();
                            return;
                        }
                }
            };
            AlertCloser closer;
            closer.startTimer (200);
            exp->onClick();
            pumpMessages (3000);
            check (closer.sawAlert, "Export with no sample shows warning alert");
            pumpMessages (200);
        }
        // Load button opens a chooser without crashing; destroying the
        // editor (from a timer, in case the chooser runs a modal loop)
        // must clean it up.
        if (auto* load = findButton (*ed2, "Load Sample..."))
        {
            check (load->onClick != nullptr, "Load button has onClick wired");
            struct EditorKiller final : public juce::Timer
            {
                std::unique_ptr<juce::AudioProcessorEditor>* target = nullptr;
                void timerCallback() override
                {
                    stopTimer();
                    if (target != nullptr)
                        target->reset();
                }
            };
            EditorKiller killer;
            killer.target = &ed2;
            killer.startTimer (600);
            load->onClick();
            pumpMessages (3000);
            check (ed2 == nullptr, "Load chooser cleaned up by editor destruction");
        }
    }
    pumpMessages (200);
}

//==============================================================================
// S15: hosted VST3 end-to-end

void testVst3()
{
    section ("S15 VST3 hosted");
    if (! gVst3Path.exists())
    {
        check (false, "VST3 bundle path exists");
        return;
    }
    juce::AudioPluginFormatManager fm;
    fm.addDefaultFormats();
    juce::AudioPluginFormat* vst3Format = nullptr;
    for (int i = 0; i < fm.getNumFormats(); ++i)
        if (fm.getFormat (i)->getName() == "VST3")
            vst3Format = fm.getFormat (i);
    check (vst3Format != nullptr, "VST3 hosting format available");
    if (vst3Format == nullptr)
        return;
    juce::OwnedArray<juce::PluginDescription> descs;
    vst3Format->findAllTypesForFile (descs, gVst3Path.getFullPathName());
    check (descs.size() == 1, "VST3 scans as exactly one plugin");
    if (descs.isEmpty())
        return;
    auto& desc = *descs[0];
    check (desc.name == "GridSliceXiphos", "VST3 name is GridSliceXiphos");
    check (desc.manufacturerName == "JunouWorks", "VST3 manufacturer JunouWorks");
    check (desc.isInstrument, "VST3 described as instrument");
    std::printf ("INFO vst3 desc in=%d out=%d (moduleinfo scan may leave these 0)\n",
                 desc.numInputChannels, desc.numOutputChannels);

    juce::String error;
    auto inst = fm.createPluginInstance (desc, 44100.0, 512, error);
    check (inst != nullptr, "VST3 instance creates");
    if (inst == nullptr)
    {
        std::printf ("INFO create error: %s\n", error.toRawUTF8());
        return;
    }
    {
        juce::StringArray names;
        for (auto* par : inst->getParameters())
            names.add (par->getName (64));
        std::printf ("INFO vst3 params=%d: %s\n", (int) names.size(),
                     names.joinIntoString (", ").toRawUTF8());
    }
    check ((int) inst->getParameters().size() >= 36, "VST3 exposes at least the 36 parameters");
    check (inst->acceptsMidi(), "VST3 accepts MIDI");
    check (inst->setBusesLayout ({ {}, { juce::AudioChannelSet::stereo() } }),
           "VST3 accepts stereo output bus layout");
    inst->enableAllBuses();
    std::printf ("INFO vst3 buses in=%d out=%d mainOutCh=%d\n",
                 inst->getTotalNumInputChannels(), inst->getTotalNumOutputChannels(),
                 inst->getMainBusNumOutputChannels());
    check (inst->getMainBusNumOutputChannels() == 2, "VST3 main output bus is stereo");

    // Load a sample by restoring a host project state: take the
    // hosted instance's own VST3PluginState wrapper and replace the
    // IComponent payload with a processor state that has the sample
    // loaded (exactly what a DAW project restore does).
    inst->prepareToPlay (44100.0, 512);
    {
        P local;
        local.prepareToPlay (44100.0, 512);
        loadBuf (local, sliceDcBuf (3675, 12), 44100.0, "vst3_src.wav");
        setParam (local, P::pidFadeMs, 0.0f);
        juce::MemoryBlock localState;
        local.getStateInformation (localState);

        juce::MemoryBlock wrapped;
        inst->getStateInformation (wrapped);
        std::unique_ptr<juce::XmlElement> head (juce::AudioProcessor::getXmlFromBinary (wrapped.getData(), (int) wrapped.getSize()));
        check (head != nullptr && head->getChildByName ("IComponent") != nullptr,
               "hosted state uses VST3PluginState/IComponent wrapper");
        if (head != nullptr)
        {
            if (auto* comp = head->getChildByName ("IComponent"))
            {
                comp->deleteAllTextElements();
                comp->addTextElement (localState.toBase64Encoding());
            }
            juce::MemoryBlock restored;
            juce::AudioProcessor::copyXmlToBinary (*head, restored);
            inst->setStateInformation (restored.getData(), (int) restored.getSize());
        }
    }

    // Hosted editor (native IPlugView embedded by the host wrapper;
    // its pixels are not capturable via JUCE component snapshots, so
    // paint correctness is covered by S14 + the standalone smoke test).
    std::unique_ptr<juce::AudioProcessorEditor> ed (inst->createEditor());
    check (ed != nullptr, "hosted VST3 creates editor");
    if (ed != nullptr)
    {
        if (ed->getWidth() < 100 || ed->getHeight() < 100)
            ed->setSize (1000, 900);
        if (! juce::Desktop::getInstance().getDisplays().displays.isEmpty())
        {
            ed->addToDesktop (juce::ComponentPeer::windowIsResizable);
            ed->setVisible (true);
        }
        pumpMessages (400);
        std::printf ("INFO vst3 editor size %dx%d\n", ed->getWidth(), ed->getHeight());
        check (ed->getWidth() == 1000 && ed->getHeight() == 900, "hosted editor reports 1000x900");
        auto snap = ed->createComponentSnapshot (ed->getLocalBounds());
        check (snap.isValid(), "hosted VST3 editor snapshot allocates");
        savePng (snap, gOutDir.getChildFile ("screenshots/vst3_editor.png"));
    }

    // Set Fade to 0 through the hosted parameter list.
    for (auto* par : inst->getParameters())
        if (par->getName (64) == "Fade (ms)")
            par->setValueNotifyingHost (0.0f);

    auto renderHosted = [&] (juce::AudioPluginInstance& plugin)
    {
        juce::AudioBuffer<float> out (2, 3675);
        out.clear();
        juce::AudioBuffer<float> block (2, 512);
        for (int start = 0; start < 3675; start += 512)
        {
            const int n = juce::jmin (512, 3675 - start);
            block.setSize (2, n, false, false, true);
            block.clear();
            juce::MidiBuffer m;
            if (start == 0)
                m.addEvent (juce::MidiMessage::noteOn (1, 47, 1.0f), 0);
            plugin.processBlock (block, m);
            out.copyFrom (0, start, block, 0, 0, n);
            out.copyFrom (1, start, block, 1, 0, n);
        }
        return out;
    };
    checkNear (meanVal (renderHosted (*inst), 0, 1000, 1000), 0.60, 0.02,
               "hosted VST3 plays slice 11 at level 0.60");

    // State round-trip through the VST3 client format: a fresh
    // instance restored from the first instance's state must reload
    // the sample (via the stored path) and play identically.
    juce::MemoryBlock st2;
    inst->getStateInformation (st2);
    check (st2.getSize() > 0, "hosted VST3 state serialises");
    ed.reset();
    inst->releaseResources();

    juce::String error2;
    auto inst2 = fm.createPluginInstance (desc, 44100.0, 512, error2);
    check (inst2 != nullptr, "second VST3 instance creates");
    if (inst2 != nullptr)
    {
        inst2->setBusesLayout ({ {}, { juce::AudioChannelSet::stereo() } });
        inst2->enableAllBuses();
        inst2->prepareToPlay (44100.0, 512);
        inst2->setStateInformation (st2.getData(), (int) st2.getSize());
        checkNear (meanVal (renderHosted (*inst2), 0, 1000, 1000), 0.60, 0.02,
                   "restored VST3 instance reloads sample and plays slice 11");
        inst2->releaseResources();
    }
}

} // namespace

int main (int argc, char* argv[])
{
   #if JUCE_LINUX
    // JUCE installs an X error handler only for standalone apps.
    // Without one, Xlib's default handler exits the process on
    // BadAtom (seen under bare Xvfb when peers set _NET properties).
    XSetErrorHandler ([] (Display*, XErrorEvent*) { return 0; });
   #endif
    juce::ScopedJuceInitialiser_GUI initialiser;

    gFixtureDir = argc > 1 ? juce::File (argv[1]) : juce::File();
    gVst3Path = argc > 2 ? juce::File (argv[2]) : juce::File();
    gOutDir = argc > 3 ? juce::File (argv[3]) : juce::File::getCurrentWorkingDirectory();
    gOutDir.createDirectory();
    gOutDir.getChildFile ("screenshots").createDirectory();
    gTmpDir = gOutDir.getChildFile ("tmp");
    gTmpDir.createDirectory();

    std::printf ("GridSliceXiphos full functional tests\n");
    std::printf ("fixtureDir=%s\nvst3=%s\noutDir=%s\n",
                 gFixtureDir.getFullPathName().toRawUTF8(),
                 gVst3Path.getFullPathName().toRawUTF8(),
                 gOutDir.getFullPathName().toRawUTF8());

    testSliceGridMath();
    testParameters();
    testLoading();
    testGridAndSync();
    testMidiPlayback();
    testPolyphony();
    testEnvelope();
    testFilterAndGain();
    testEqIso();
    testReverbClipper();
    testLufs();
    testExport();
    testState();
    testRobustness();
    testEditor();
    testVst3();

    std::printf ("\n==== SUMMARY: %d checks, %d failures ====\n", gChecks, gFailures);
    return gFailures == 0 ? 0 : 1;
}
