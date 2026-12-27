// pluminate-voice: macOS's own recorder and speech recognition, so voice input needs nothing
// installed. A program of its own: a refused or missing permission cannot take the chat down.
//
//   pluminate-voice check             exit 0 when usable; never prompts
//   pluminate-voice record            raw 16 kHz mono s16le on stdout until SIGTERM
//   pluminate-voice transcribe <wav>  the text on stdout, recognised on this Mac only
//
// The language is PL_AI_VOICE_LOCALE (such as ar-SA), else the system's.
#import <AVFoundation/AVFoundation.h>
#import <AudioToolbox/AudioToolbox.h>
#import <Foundation/Foundation.h>
#import <Speech/Speech.h>

#include <csignal>
#include <unistd.h>

static int fail(NSString *message) {
    fprintf(stderr, "%s\n", message.UTF8String);
    return 1;
}

static NSString *const kSpeechDenied =
    @"Speech recognition is not allowed. Allow your terminal app in System Settings > Privacy & Security > "
    @"Speech Recognition, then restart it.";
static NSString *const kMicDenied =
    @"The microphone is not allowed. Allow your terminal app in System Settings > Privacy & Security > "
    @"Microphone, then restart it.";

// Runs the loop until `done` or for `seconds`.
static void waitFor(BOOL (^done)(void), NSTimeInterval seconds) {
    NSDate *end = [NSDate dateWithTimeIntervalSinceNow:seconds];
    while (!done() && end.timeIntervalSinceNow > 0)
        [[NSRunLoop currentRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.05]];
}

// A recogniser that works without the network, or nil with the reason in `problem`.
static SFSpeechRecognizer *recognizer(NSString **problem) {
    NSString *asked = NSProcessInfo.processInfo.environment[@"PL_AI_VOICE_LOCALE"];
    // One that was asked for is not swapped for another, and the system's only for one of the same language:
    // speech in one language written down as another is nonsense.
    NSString *current = NSLocale.currentLocale.localeIdentifier;
    NSString *language = NSLocale.currentLocale.languageCode;
    NSMutableArray<NSString *> *names = [NSMutableArray arrayWithObject:asked.length ? asked : current];
    if (!asked.length) {
        if ([language isEqualToString:@"en"]) [names addObject:@"en-US"];
        for (NSLocale *other in SFSpeechRecognizer.supportedLocales)
            if ([other.languageCode isEqualToString:language]) [names addObject:other.localeIdentifier];
    }
    for (NSString *name in names) {
        SFSpeechRecognizer *found = [[SFSpeechRecognizer alloc] initWithLocale:[NSLocale localeWithLocaleIdentifier:name]];
        if (found && found.supportsOnDeviceRecognition) return found;
    }
    *problem = [NSString stringWithFormat:
        @"macOS cannot recognise %@ on this Mac. Turn on Dictation for that language in System Settings > "
        @"Keyboard, or set PL_AI_VOICE_LOCALE to another (such as en-US).", names.firstObject];
    return nil;
}

static int check() {
    const auto speech = SFSpeechRecognizer.authorizationStatus;
    if (speech == SFSpeechRecognizerAuthorizationStatusDenied || speech == SFSpeechRecognizerAuthorizationStatusRestricted)
        return fail(kSpeechDenied);
    const auto mic = [AVCaptureDevice authorizationStatusForMediaType:AVMediaTypeAudio];
    if (mic == AVAuthorizationStatusDenied || mic == AVAuthorizationStatusRestricted) return fail(kMicDenied);
    NSString *problem = nil;
    return recognizer(&problem) ? 0 : fail(problem);
}

static volatile sig_atomic_t stopRequested = 0;

static void writeAudio(void *, AudioQueueRef queue, AudioQueueBufferRef buffer, const AudioTimeStamp *, UInt32,
                       const AudioStreamPacketDescription *) {
    const char *data = static_cast<const char *>(buffer->mAudioData);
    for (size_t left = buffer->mAudioDataByteSize; left > 0;) {
        const ssize_t written = write(STDOUT_FILENO, data, left);
        if (written <= 0) _exit(1); // nobody is listening any more
        data += written;
        left -= written;
    }
    AudioQueueEnqueueBuffer(queue, buffer, 0, nullptr);
}

static int record() {
    signal(SIGTERM, [](int) { stopRequested = 1; });
    __block int allowed = -1;
    [AVCaptureDevice requestAccessForMediaType:AVMediaTypeAudio completionHandler:^(BOOL granted) { allowed = granted; }];
    waitFor(^{ return BOOL(allowed >= 0 || stopRequested); }, 60);
    if (stopRequested) return 0;
    if (allowed != 1) return fail(kMicDenied);

    AudioStreamBasicDescription format = {};
    format.mSampleRate = 16000;
    format.mFormatID = kAudioFormatLinearPCM;
    format.mFormatFlags = kLinearPCMFormatFlagIsSignedInteger | kLinearPCMFormatFlagIsPacked;
    format.mChannelsPerFrame = 1;
    format.mBitsPerChannel = 16;
    format.mBytesPerFrame = format.mBytesPerPacket = 2;
    format.mFramesPerPacket = 1;

    AudioQueueRef queue = nullptr;
    OSStatus status = AudioQueueNewInput(&format, writeAudio, nullptr, CFRunLoopGetCurrent(), kCFRunLoopCommonModes, 0, &queue);
    for (int i = 0; status == noErr && i < 3; ++i) {
        AudioQueueBufferRef buffer = nullptr;
        status = AudioQueueAllocateBuffer(queue, 3200, &buffer); // a tenth of a second
        if (status == noErr) status = AudioQueueEnqueueBuffer(queue, buffer, 0, nullptr);
    }
    if (status == noErr) status = AudioQueueStart(queue, nullptr);
    if (status != noErr) return fail([NSString stringWithFormat:@"The microphone could not be opened (%d).", int(status)]);

    while (!stopRequested) CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.05, false);
    // Not at once: the last words are still on their way.
    AudioQueueFlush(queue);
    AudioQueueStop(queue, false);
    CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.3, false);
    AudioQueueDispose(queue, true);
    return 0;
}

static int transcribe(NSString *path) {
    __block NSInteger status = -1;
    [SFSpeechRecognizer requestAuthorization:^(SFSpeechRecognizerAuthorizationStatus s) { status = s; }];
    waitFor(^{ return BOOL(status >= 0); }, 60);
    if (status != SFSpeechRecognizerAuthorizationStatusAuthorized) return fail(kSpeechDenied);
    NSString *problem = nil;
    SFSpeechRecognizer *speech = recognizer(&problem);
    if (!speech) return fail(problem);
    if (![NSFileManager.defaultManager isReadableFileAtPath:path]) return fail(@"failed to read audio");

    SFSpeechURLRecognitionRequest *request = [[SFSpeechURLRecognitionRequest alloc] initWithURL:[NSURL fileURLWithPath:path]];
    request.requiresOnDeviceRecognition = YES; // the audio never leaves the machine
    request.shouldReportPartialResults = NO;
    request.addsPunctuation = YES;
    // Words likely to be said here, which it would otherwise take for everyday ones.
    request.contextualStrings = @[ @"Ctrl-R", @"Claude", @"Codex", @"opencode", @"Gemini", @"agy", @"pluminate",
                                   @"transcription", @"commit", @"diff", @"worktree", @"refactor", @"README" ];

    // Each pause ends a piece, and each piece arrives as a result of its own.
    NSMutableArray<NSString *> *pieces = [NSMutableArray array];
    __block NSTimeInterval from = -1; // where in the audio the last piece starts
    __block BOOL done = NO;
    __block NSError *error = nil;
    [speech recognitionTaskWithRequest:request resultHandler:^(SFSpeechRecognitionResult *result, NSError *failure) {
        if (result) {
            NSString *text = result.bestTranscription.formattedString;
            if (text.length) {
                // The same stretch again replaces its piece; the same words said again are a new one.
                const NSTimeInterval start = result.bestTranscription.segments.firstObject.timestamp;
                if (pieces.count && start == from) [pieces removeLastObject];
                [pieces addObject:text];
                from = start;
            }
            done = result.isFinal;
        }
        if (failure) {
            error = failure;
            done = YES;
        }
    }];
    // A long stretch without a pause brings nothing for a while, so the limit goes by the audio's length.
    const unsigned long long bytes = [[NSFileManager.defaultManager attributesOfItemAtPath:path error:nil] fileSize];
    waitFor(^{ return done; }, 60 + bytes / 32000.0); // 16 kHz, 16 bits

    // 1110 is "no speech detected": nothing to print rather than a failure.
    const BOOL silence = [error.domain isEqualToString:@"kAFAssistantErrorDomain"] && error.code == 1110;
    if (error && !silence && !pieces.count) return fail(error.localizedDescription);
    if (!done && !pieces.count) return fail(@"Speech recognition did not answer.");
    if (!done || (error && !silence)) [pieces addObject:@"[transcription incomplete]"]; // never passed off as all
    printf("%s\n", [pieces componentsJoinedByString:@" "].UTF8String);
    return 0;
}

int main(int argc, char **argv) {
    @autoreleasepool {
        NSString *mode = argc > 1 ? @(argv[1]) : @"";
        if ([mode isEqualToString:@"check"]) return check();
        if ([mode isEqualToString:@"record"]) return record();
        if ([mode isEqualToString:@"transcribe"] && argc > 2) return transcribe(@(argv[2]));
        return fail(@"Use: pluminate-voice check | record | transcribe <wav>");
    }
}
