#pragma once
#include <juce_gui_extra/juce_gui_extra.h>
#include "PluginProcessor.h"

class WaveStemEditor : public juce::AudioProcessorEditor, private juce::Timer {
public:
    explicit WaveStemEditor(WaveStemProcessor&);
    ~WaveStemEditor() override;
    void resized() override;
    void paint(juce::Graphics& g) override { g.fillAll(juce::Colour(0xff111213)); }

    static constexpr int baseW = 1600, baseH = 900;   // 16:9, same stage as the web page

private:
    WaveStemProcessor& proc;
    std::unique_ptr<juce::WebBrowserComponent> web;
    std::unique_ptr<juce::FileChooser> chooser;
    std::map<juce::String, float> lastSent;
    bool uiReady = false;
    int lastLanes = -1, tick = 0;
    juce::String upName; juce::MemoryBlock upData;

    void timerCallback() override;
    void emit(const juce::String& id, const juce::var& obj);
    void handle(const juce::String& id, const juce::var& v);
    void sendParams(bool onlyChanged);
    void doExport(const juce::String& what, int lane);
    std::optional<juce::WebBrowserComponent::Resource> getResource(const juce::String& url);
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(WaveStemEditor)
};
