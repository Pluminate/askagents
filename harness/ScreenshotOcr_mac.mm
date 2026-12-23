#import <AppKit/AppKit.h>
#import <Vision/Vision.h>

#include <QString>
#include <QStringList>

namespace AiAgent {

QStringList recognizeImageTextMac(const QString &imagePath) {
    QStringList result;
    @autoreleasepool {
        NSString *nsPath = [NSString stringWithUTF8String:imagePath.toUtf8().constData()];
        NSImage *img = [[NSImage alloc] initWithContentsOfFile:nsPath];
        if (!img) return result;
        CGImageRef cgImg = [img CGImageForProposedRect:nil context:nil hints:nil];
        if (!cgImg) return result;

        VNRecognizeTextRequest *req = [[VNRecognizeTextRequest alloc] init];
        req.recognitionLevel = VNRequestTextRecognitionLevelAccurate;
        req.usesLanguageCorrection = NO;

        VNImageRequestHandler *handler = [[VNImageRequestHandler alloc] initWithCGImage:cgImg options:@{}];
        NSError *err = nil;
        if (![handler performRequests:@[req] error:&err] || err) {
            return result;
        }
        for (VNRecognizedTextObservation *obs in req.results) {
            NSArray<VNRecognizedText *> *cands = [obs topCandidates:1];
            if (cands.count == 0) continue;
            NSString *str = cands[0].string;
            if (str.length == 0) continue;
            const QString qs = QString::fromUtf8([str UTF8String]).trimmed();
            if (!qs.isEmpty()) result << qs;
        }
    }
    return result;
}

} // namespace AiAgent
