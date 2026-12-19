add_library(nexa_voice STATIC
    EngineLocator.h EngineLocator.cc
    VoiceBackends.h VoiceBackends.cc
    VoiceTools.h VoiceTools.cc
    Wav.h Wav.cc
    capture/AudioCapture.h capture/AudioCapture.cc
    capture/AudioConverter.h capture/AudioConverter.cc
    capture/EnergyVad.h capture/EnergyVad.cc
    capture/IAudioInput.h
    capture/MicrophoneCheck.h capture/MicrophoneCheck.cc
    capture/RecordedAudioInput.h capture/RecordedAudioInput.cc
    listen/AudioRing.h listen/AudioRing.cc
    listen/EnergyVoiceDetector.h listen/EnergyVoiceDetector.cc
    listen/IAudioFilter.h
    listen/IVoiceDetector.h
    listen/ListeningFront.h listen/ListeningFront.cc
    listen/NoiseReducer.h listen/NoiseReducer.cc
    listen/SileroVoiceDetector.h listen/SileroVoiceDetector.cc
    listen/ISpeakerGate.h
    listen/SpeakerGate.h listen/SpeakerGate.cc
    listen/VoiceProfile.h listen/VoiceProfile.cc
    pipeline/VoicePipeline.h pipeline/VoicePipeline.cc
    pipeline/WakeWordDetector.h pipeline/WakeWordDetector.cc
    stt/CloudRecognizer.h stt/CloudRecognizer.cc
    stt/ISpeechRecognizer.h
    stt/RecognizerChain.h stt/RecognizerChain.cc
    stt/Transcript.h stt/Transcript.cc
    tts/AudioFileDecoder.h tts/AudioFileDecoder.cc
    tts/ClonedVoiceSynthesizer.h tts/ClonedVoiceSynthesizer.cc
    tts/CloudSynthesizer.h tts/CloudSynthesizer.cc
    tts/CloudVoices.h tts/CloudVoices.cc
    tts/ISpeechSynthesizer.h
    tts/ITextToSpeech.h
    tts/LiveAudioPlayer.h tts/LiveAudioPlayer.cc
    tts/PcmPlayer.h tts/PcmPlayer.cc
    tts/Phonemizer.h tts/Phonemizer.cc
    tts/PiperSynthesizer.h tts/PiperSynthesizer.cc
    tts/SentenceChunker.h tts/SentenceChunker.cc
    tts/SpeechdTtsBackend.h tts/SpeechdTtsBackend.cc
    tts/SynthesizedSpeech.h tts/SynthesizedSpeech.cc
    tts/TtsFileRenderer.h tts/TtsFileRenderer.cc
    tts/VoiceSample.h tts/VoiceSample.cc
    wake/IWakeSpotter.h
    wake/KeywordSpotter.h wake/KeywordSpotter.cc
    wake/SherpaRuntime.h wake/SherpaRuntime.cc
    wake/sherpa/c-api.h
    wake/WakePhrases.h wake/WakePhrases.cc
    wake/WordPieces.h wake/WordPieces.cc
)

# Where a packaged build keeps the speech engines (empty for a source build: the user's folder only).
target_compile_definitions(nexa_voice PRIVATE NEXA_ENGINE_DIR="${NEXA_ENGINE_DIR}")

target_link_libraries(nexa_voice
    PUBLIC
        nexa_core
        Qt6::Multimedia
        Qt6::TextToSpeech
    PRIVATE
        nexa_options
)

if(NEXA_BUILD_WHISPER)
    target_sources(nexa_voice PRIVATE stt/WhisperRecognizer.h stt/WhisperRecognizer.cc)
    target_compile_definitions(nexa_voice PRIVATE NEXA_HAVE_WHISPER)
    target_link_libraries(nexa_voice PRIVATE whisper)
endif()
