#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_dsp/juce_dsp.h>
#include <atomic>
#include <memory>
#include "SliceGrid.h"

//==============================================================================
// GridSliceXiphos — a Slicex-style instrument whose slices are cut on a
// BPM x note-division grid (the thing Slicex cannot do).
//
//  - Load one sample (wav/aif/flac/mp3/ogg).
//  - Slices are generated from BPM + division + offset, from the head
//    of the file, at equal intervals. Nothing is detected or guessed.
//  - Slice i plays from MIDI note (rootNote + i), like Slicex.
//  - Optional host-tempo sync, per-plugin filter, slice WAV export
//    (including a BMS #WAV definition list).
//==============================================================================

struct LoadedSample
{
    juce::AudioBuffer<float> buffer;
    double sampleRate = 44100.0;
    juce::String name;
    juce::File file;
};

class GridSliceXiphosProcessor final : public juce::AudioProcessor
{
public:
    GridSliceXiphosProcessor();
    ~GridSliceXiphosProcessor() override;

    //==========================================================================
    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    bool isBusesLayoutSupported (const BusesLayout& layouts) const override;
    void processBlock (juce::AudioBuffer<float>&, juce::MidiBuffer&) override;

    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }

    const juce::String getName() const override { return "GridSliceXiphos"; }
    bool acceptsMidi() const override { return true; }
    bool producesMidi() const override { return false; }
    bool isMidiEffect() const override { return false; }
    double getTailLengthSeconds() const override { return 3.0; } // reverb tail

    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return {}; }
    void changeProgramName (int, const juce::String&) override {}

    void getStateInformation (juce::MemoryBlock& destData) override;
    void setStateInformation (const void* data, int sizeInBytes) override;

    //==========================================================================
    // Sample / grid API used by the editor (message thread).
    bool loadSample (const juce::File& file);
    std::shared_ptr<const LoadedSample> currentSample() const
    {
        return std::atomic_load_explicit (&sample, std::memory_order_acquire);
    }
    int getSampleVersion() const { return sampleVersion.load(); }

    double effectiveBpm() const;          // manual BPM or host BPM when synced
    double currentSliceLengthSamples() const;  // in file samples, 0 if no sample
    int    currentNumSlices() const;
    long long sliceStartSamples (int index) const;
    long long sliceEndSamples (int index) const;

    void auditionSlice (int index) { auditionRequest.store (index); }
    int  getCurrentlyPlayingSlice() const { return playingSlice.load(); }

    // Writes every slice as a WAV file plus "_map.txt" (and a bms/
    // subfolder with base-36 names + "#WAV" lines). Returns slice count.
    int exportSlices (const juce::File& outputDir, juce::String& errorMessage);

    juce::AudioProcessorValueTreeState& getApvts() { return apvts; }
    juce::AudioFormatManager& getFormatManager() { return formatManager; }

    static juce::AudioProcessorValueTreeState::ParameterLayout createParameterLayout();

    // Parameter IDs
    static constexpr const char* pidBpm        = "bpm";
    static constexpr const char* pidSyncHost   = "syncHost";
    static constexpr const char* pidDivision   = "division";
    static constexpr const char* pidOffsetMs   = "offsetMs";
    static constexpr const char* pidRootNote   = "rootNote";
    static constexpr const char* pidPlayMode   = "playMode";   // 0 one-shot, 1 gate
    static constexpr const char* pidFadeMs     = "fadeMs";
    static constexpr const char* pidFilterType = "filterType"; // 0 off 1 LP 2 HP 3 BP
    static constexpr const char* pidCutoff     = "cutoff";
    static constexpr const char* pidResonance  = "resonance";
    static constexpr const char* pidGainDb     = "gainDb";
    static constexpr const char* pidImgOpacity = "imgOpacity";
    static constexpr const char* pidSkin       = "skin"; // choice, see createParameterLayout
    static constexpr const char* pidAttack     = "attackMs";
    static constexpr const char* pidDecay      = "decayMs";
    static constexpr const char* pidSustain    = "sustainPct";
    static constexpr const char* pidRelease    = "releaseMs";
    static constexpr const char* pidUiColor    = "uiColor";    // 0 normal, 1 P, 2 D, 3 T
    static constexpr const char* pidBgAspect   = "bgAspect";   // 0 native, 1 4:3->16:9, 2 16:10->16:9
    static constexpr const char* pidSensitivity = "sensitivity"; // drag sensitivity choice
    // v1.4 master chain: EQ / ISO, reverb, clipper, LUFS meter (monitor only)
    static constexpr const char* pidEqMode     = "eqMode";     // 0 digital, 1 N, 2 ISO
    static constexpr const char* pidEqLowGain  = "eqLowGain";
    static constexpr const char* pidEqMidGain  = "eqMidGain";
    static constexpr const char* pidEqHighGain = "eqHighGain";
    static constexpr const char* pidEqLowFreq  = "eqLowFreq";
    static constexpr const char* pidEqMidFreq  = "eqMidFreq";
    static constexpr const char* pidEqHighFreq = "eqHighFreq";
    static constexpr const char* pidIsoLow     = "isoLow";
    static constexpr const char* pidIsoMid     = "isoMid";
    static constexpr const char* pidIsoHigh    = "isoHigh";
    static constexpr const char* pidRevMix     = "revMix";
    static constexpr const char* pidRevSize    = "revSize";
    static constexpr const char* pidRevDamp    = "revDamp";
    static constexpr const char* pidRevWidth   = "revWidth";
    static constexpr const char* pidClipCeil   = "clipCeil";
    static constexpr const char* pidClipAmt    = "clipAmt";

    // LUFS meter values (read by the editor; measurement only)
    float getLufsMomentary() const { return lufsM.load(); }
    float getLufsShortTerm() const { return lufsS.load(); }
    float getPeakDbfs() const { return peakDb.load(); }

private:
    //==========================================================================
    struct Voice
    {
        bool active = false;
        bool releasing = false;
        int  sliceIndex = -1;
        int  midiNote = -1;
        double pos = 0.0;        // read position, in file samples
        double endPos = 0.0;     // slice end, in file samples
        float velocity = 1.0f;
        double env = 0.0;        // current envelope level 0..1
        int envStage = 0;        // 0 attack, 1 decay, 2 sustain, 3 release
        juce::uint64 startOrder = 0; // for oldest-voice stealing
    };

    void startVoice (int sliceIndex, int midiNote, float velocity,
                     std::shared_ptr<const LoadedSample>& snap);
    void renderVoices (juce::AudioBuffer<float>& buffer,
                       std::shared_ptr<const LoadedSample>& snap);
    void applyEqOrIso (juce::AudioBuffer<float>& buffer);
    void applyClipper (juce::AudioBuffer<float>& buffer);
    void measureLufs (juce::AudioBuffer<float>& buffer);
    float paramFloat (const char* id) const
    {
        return apvts.getRawParameterValue (id)->load();
    }

    juce::AudioProcessorValueTreeState apvts;
    juce::AudioFormatManager formatManager;

    std::shared_ptr<const LoadedSample> sample; // accessed via atomic_load/store
    std::atomic<int> sampleVersion { 0 };
    std::atomic<int> auditionRequest { -1 };
    std::atomic<int> playingSlice { -1 };
    std::atomic<double> hostBpm { 0.0 };

    std::array<Voice, 32> voices;               // audio thread only
    juce::uint64 voiceCounter = 0;              // audio thread only
    juce::dsp::StateVariableTPTFilter<float> filterL, filterR;
    double currentHostSampleRate = 44100.0;

    // Master chain (audio thread only)
    using IIRFilter = juce::dsp::IIR::Filter<float>;
    std::array<IIRFilter, 2> eqLow, eqMid, eqHigh;
    // EQ coefficient cache (recompute only when parameters change, so
    // the audio thread does not allocate coefficient objects per block)
    int lastEqMode = -1;
    double lastEqSr = 0.0;
    float lastEqGains[3] = { 0.0f, 0.0f, 0.0f };
    float lastEqFreqs[3] = { 0.0f, 0.0f, 0.0f };
    std::array<IIRFilter, 2> isoLpA, isoLpB, isoHpA, isoHpB; // LR4 crossovers
    std::array<IIRFilter, 2> isoMidLpA, isoMidLpB, isoMidHpA, isoMidHpB; // mid band
    juce::AudioBuffer<float> isoLowBuf, isoMidBuf, isoHighBuf;
    juce::dsp::Reverb reverb;

    // LUFS (BS.1770 K-weighting) measurement. Block stats are
    // aggregated into ~5ms hops so the Short-term window covers 3s
    // regardless of the host block size.
    std::array<IIRFilter, 2> kShelf, kHp;
    struct BlockStat { double sumSq = 0.0; int n = 0; };
    std::array<BlockStat, 1024> statRing {};
    int statHead = 0;
    double lufsPendingSq = 0.0;
    int lufsPendingN = 0;
    std::atomic<float> lufsM { -70.0f }, lufsS { -70.0f }, peakDb { -70.0f };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (GridSliceXiphosProcessor)
};
