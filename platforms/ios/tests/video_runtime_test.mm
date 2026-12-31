#import <AVFoundation/AVFoundation.h>
#import <UIKit/UIKit.h>
#import <CoreMedia/CoreMedia.h>
#import <CoreVideo/CoreVideo.h>

#include "mediaOptimizer/video_optimizer.hpp"

#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <string>

namespace fs = std::filesystem;

struct VideoInspection {
	NSUInteger decoded_frames = 0;
	NSUInteger video_tracks = 0;
	NSUInteger audio_tracks = 0;
	double duration = 0.0;
	float fps = 0.0f;
	int width = 0;
	int height = 0;
	uintmax_t file_size = 0;
};

static void write_report(const std::string& report) {
	NSString* documents =
		NSSearchPathForDirectoriesInDomains(
			NSDocumentDirectory,
			NSUserDomainMask,
			YES
		).firstObject;

	NSString* path =
		[documents stringByAppendingPathComponent:@"test-report.txt"];

	NSString* content =
		[NSString stringWithUTF8String:report.c_str()];

	[content writeToFile:path
		atomically:YES
		encoding:NSUTF8StringEncoding
		error:nil];
}

template<typename Log>
static bool inspect_video(
	const fs::path& path,
	const std::string& label,
	VideoInspection& inspection,
	const Log& log
) {
	if(!fs::exists(path)) {
		log("FAIL: " + label + " file does not exist.");
		return false;
	}

	inspection.file_size = fs::file_size(path);

	NSURL* url =
		[NSURL fileURLWithPath:
			[NSString stringWithUTF8String:path.string().c_str()]
		];

	AVURLAsset* asset =
		[AVURLAsset URLAssetWithURL:url options:nil];

	NSArray<AVAssetTrack*>* video_tracks =
		[asset tracksWithMediaType:AVMediaTypeVideo];

	NSArray<AVAssetTrack*>* audio_tracks =
		[asset tracksWithMediaType:AVMediaTypeAudio];

	inspection.video_tracks = video_tracks.count;
	inspection.audio_tracks = audio_tracks.count;
	inspection.duration = CMTimeGetSeconds(asset.duration);

	log("========== " + label + " ==========");
	log("File size: " + std::to_string(inspection.file_size) + " bytes");
	log("Duration: " + std::to_string(inspection.duration) + " seconds");
	log("Video tracks: " + std::to_string(inspection.video_tracks));
	log("Audio tracks: " + std::to_string(inspection.audio_tracks));

	if(inspection.video_tracks == 0) {
		log("FAIL: " + label + " has no video track.");
		return false;
	}

	if(!std::isfinite(inspection.duration) || inspection.duration <= 0.0) {
		log("FAIL: Invalid " + label + " duration.");
		return false;
	}

	AVAssetTrack* video_track = video_tracks.firstObject;
	CGSize dimensions = video_track.naturalSize;

	inspection.width = static_cast<int>(std::abs(dimensions.width));
	inspection.height = static_cast<int>(std::abs(dimensions.height));
	inspection.fps = video_track.nominalFrameRate;

	log("Dimensions: " +
		std::to_string(inspection.width) + "x" +
		std::to_string(inspection.height));

	log("Nominal FPS: " + std::to_string(inspection.fps));

	if(inspection.width <= 0 || inspection.height <= 0) {
		log("FAIL: Invalid " + label + " dimensions.");
		return false;
	}

	NSDictionary* settings = @{
		(id)kCVPixelBufferPixelFormatTypeKey:
			@(kCVPixelFormatType_32BGRA)
	};

	NSError* reader_error = nil;

	AVAssetReader* reader =
		[[AVAssetReader alloc] initWithAsset:asset error:&reader_error];

	if(reader == nil) {
		log("FAIL: Could not create " + label + " reader.");

		if(reader_error != nil)
			log("Reader error: " +
				std::string(reader_error.localizedDescription.UTF8String));

		return false;
	}

	AVAssetReaderTrackOutput* track_output =
		[[AVAssetReaderTrackOutput alloc]
			initWithTrack:video_track
			outputSettings:settings];

	if(![reader canAddOutput:track_output]) {
		log("FAIL: Could not add " + label + " decoder output.");
		return false;
	}

	[reader addOutput:track_output];

	if(![reader startReading]) {
		log("FAIL: Could not start " + label + " decoding.");

		if(reader.error != nil)
			log("Reader error: " +
				std::string(reader.error.localizedDescription.UTF8String));

		return false;
	}

	CMSampleBufferRef sample = nullptr;

	while((sample = [track_output copyNextSampleBuffer]) != nullptr) {
		++inspection.decoded_frames;
		CFRelease(sample);
	}

	if(reader.status == AVAssetReaderStatusFailed) {
		log("FAIL: " + label + " video decoding failed.");

		if(reader.error != nil)
			log("Reader error: " +
				std::string(reader.error.localizedDescription.UTF8String));

		return false;
	}

	if(reader.status != AVAssetReaderStatusCompleted) {
		log("FAIL: " + label + " decoding did not reach the end.");
		log("Reader status: " + std::to_string(reader.status));
		return false;
	}

	if(inspection.decoded_frames == 0) {
		log("FAIL: No " + label + " video frames were decoded.");
		return false;
	}

	log("Decoded frames: " +
		std::to_string(inspection.decoded_frames));

	log(label + " video decoding: completed");

	return true;
}

static int run_test() {
	std::string report = "RUNNING: run_test entered\n";
	write_report(report);

	auto log = [&report](const std::string& line) {
		report += line + "\n";
		std::cout << line << std::endl;
		write_report(report);
	};

	@autoreleasepool {
		try {
			NSString* resource =
				[[NSBundle mainBundle] pathForResource:@"esh"
					ofType:@"mp4"];

			if(resource == nil) {
				log("FAIL: esh.mp4 resource not found.");
				write_report(report);
				return 1;
			}

			NSString* documents =
				NSSearchPathForDirectoriesInDomains(
					NSDocumentDirectory,
					NSUserDomainMask,
					YES
				).firstObject;

			NSString* output =
				[documents stringByAppendingPathComponent:@"optimized.mp4"];

			const fs::path input_path(
				[[resource stringByStandardizingPath] fileSystemRepresentation]
			);

			const fs::path output_path(
				[[output stringByStandardizingPath] fileSystemRepresentation]
			);

			log("========== iOS VIDEO COMPARISON TEST ==========");
			log("Input: " + input_path.string());
			log("Output: " + output_path.string());

			if(!fs::exists(input_path)) {
				log("FAIL: Original fixture does not exist.");
				write_report(report);
				return 2;
			}

			const uintmax_t original_size = fs::file_size(input_path);

			NSData* original_snapshot =
				[NSData dataWithContentsOfFile:
					[NSString stringWithUTF8String:input_path.string().c_str()]
				];

			if(original_snapshot == nil) {
				log("FAIL: Could not snapshot original file.");
				write_report(report);
				return 3;
			}

			VideoInspection original;

			if(!inspect_video(
				input_path,
				"ORIGINAL VIDEO",
				original,
				log
			)) {
				write_report(report);
				return 4;
			}

			log("========== OPTIMIZATION ==========");

			mediaopt::VideoConfig config;

			const mediaopt::Result result =
				mediaopt::optimize_video(input_path, output_path, config);

			switch(result.status) {
				case mediaopt::Status::Optimized:
					log("Status: Optimized");
					break;

				case mediaopt::Status::OriginalKept:
					log("Status: OriginalKept");
					break;

				case mediaopt::Status::Error:
					log("Status: Error");
					break;
			}

			log("Reported input size: " +
				std::to_string(result.input_size));

			log("Reported output size: " +
				std::to_string(result.output_size));

			if(!result.reason.empty())
				log("Reason: " + result.reason);

			if(!result.error.empty())
				log("Error: " + result.error);

			if(!result.success()) {
				log("FAIL: optimize_video returned an error.");
				write_report(report);
				return 5;
			}

			if(!fs::exists(result.output_path)) {
				log("FAIL: Optimizer result file does not exist.");
				write_report(report);
				return 6;
			}

			const uintmax_t actual_result_size =
				fs::file_size(result.output_path);

			if(actual_result_size != result.output_size) {
				log("FAIL: Optimizer result size mismatch.");
				write_report(report);
				return 7;
			}

			if(result.input_size != original_size) {
				log("FAIL: Reported input size differs from original.");
				write_report(report);
				return 8;
			}

			const fs::path verified_output_path =
				output_path.parent_path() / "verified-output.mp4";

			fs::copy_file(
				result.output_path,
				verified_output_path,
				fs::copy_options::overwrite_existing
			);

			log("Verified output: " + verified_output_path.string());

			VideoInspection optimized;

			if(!inspect_video(
				verified_output_path,
				"RESULT VIDEO",
				optimized,
				log
			)) {
				write_report(report);
				return 9;
			}

			log("========== COMPARISON ==========");

			const double duration_difference =
				std::abs(original.duration - optimized.duration);

			log("Original duration: " +
				std::to_string(original.duration));

			log("Result duration: " +
				std::to_string(optimized.duration));

			log("Duration difference: " +
				std::to_string(duration_difference) + " seconds");

			if(duration_difference > 1.0) {
				log("FAIL: Original and result durations differ by more than 1 second.");
				write_report(report);
				return 10;
			}

			if(original.audio_tracks != optimized.audio_tracks) {
				log("FAIL: Audio track count changed.");
				write_report(report);
				return 11;
			}

			log("Audio tracks: preserved");

			if(original.video_tracks != optimized.video_tracks) {
				log("FAIL: Video track count changed.");
				write_report(report);
				return 19;
			}

			log("Video tracks: preserved");

			if(optimized.width > config.max_width ||
				optimized.height > config.max_height) {
				log("FAIL: Result dimensions exceed configured limits.");
				write_report(report);
				return 20;
			}

			if(optimized.width > original.width ||
				optimized.height > original.height) {
				log("FAIL: Result dimensions unexpectedly increased.");
				write_report(report);
				return 21;
			}

			const double original_ratio =
				static_cast<double>(original.width) /
				static_cast<double>(original.height);

			const double optimized_ratio =
				static_cast<double>(optimized.width) /
				static_cast<double>(optimized.height);

			if(std::abs(original_ratio - optimized_ratio) > 0.01) {
				log("FAIL: Result aspect ratio changed.");
				write_report(report);
				return 22;
			}

			log("Dimensions: within configured limits");
			log("Aspect ratio: preserved");

			if(optimized.fps <= 0.0f ||
				optimized.fps > static_cast<float>(config.max_fps) + 1.0f) {
				log("FAIL: Result FPS is outside the configured limits.");
				write_report(report);
				return 12;
			}

			log("FPS limit: respected");

			if(result.status == mediaopt::Status::Optimized) {
				if(optimized.file_size >= original.file_size) {
					log("FAIL: Optimized result is not smaller than original.");
					write_report(report);
					return 13;
				}
			}
			else if(result.status == mediaopt::Status::OriginalKept) {
				if(optimized.file_size != original.file_size) {
					log("FAIL: OriginalKept result has a different file size.");
					write_report(report);
					return 14;
				}
			}
			else {
				log("FAIL: Unexpected optimizer status.");
				write_report(report);
				return 15;
			}

			const double saved_bytes =
				static_cast<double>(original.file_size) -
				static_cast<double>(optimized.file_size);

			const double saved_percent =
				(original.file_size == 0)
					? 0.0
					: saved_bytes * 100.0 /
						static_cast<double>(original.file_size);

			log("Original size: " +
				std::to_string(original.file_size) + " bytes");

			log("Result size: " +
				std::to_string(optimized.file_size) + " bytes");

			log("Space saved: " +
				std::to_string(saved_bytes) + " bytes");

			log("Size reduction: " +
				std::to_string(saved_percent) + "%");

			if(![original_snapshot isEqualToData:
				[NSData dataWithContentsOfFile:
					[NSString stringWithUTF8String:input_path.string().c_str()]
				]]) {
				log("FAIL: Original input file was modified.");
				write_report(report);
				return 16;
			}

			log("Original file integrity: preserved");
			log("Original decoded frames: " +
				std::to_string(original.decoded_frames));

			log("Result decoded frames: " +
				std::to_string(optimized.decoded_frames));

			log("Original video: fully decoded");
			log("Result video: fully decoded");

			log("PASS: iOS video comparison test succeeded.");

			write_report(report);
			return 0;
		}
		catch(const std::exception& exception) {
			log(std::string("EXCEPTION: ") + exception.what());
			write_report(report);
			return 17;
		}
		catch(...) {
			log("EXCEPTION: Unknown error.");
			write_report(report);
			return 18;
		}
	}
}

@interface VideoRuntimeTestDelegate : UIResponder <UIApplicationDelegate>
@end

@implementation VideoRuntimeTestDelegate

- (BOOL)application:(UIApplication*)application
	didFinishLaunchingWithOptions:(NSDictionary*)options {
	(void)application;
	(void)options;

	dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
		const int status = run_test();
		exit(status);
	});

	return YES;
}

@end

int main(int argc, char* argv[]) {
	@autoreleasepool {
		return UIApplicationMain(
			argc,
			argv,
			nil,
			NSStringFromClass([VideoRuntimeTestDelegate class])
		);
	}
}
