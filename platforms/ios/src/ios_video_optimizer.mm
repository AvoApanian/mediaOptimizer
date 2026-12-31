#include "mediaOptimizer/video_optimizer.hpp"

#import <AVFoundation/AVFoundation.h>
#import <AudioToolbox/AudioToolbox.h>
#import <CoreImage/CoreImage.h>
#import <CoreMedia/CoreMedia.h>
#import <CoreVideo/CoreVideo.h>

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <limits>
#include <stdexcept>
#include <string>
#include <system_error>
#include <vector>
#include <cctype>

#include <unistd.h>

namespace mediaopt {
namespace {

namespace fs = std::filesystem;

struct TemporaryFile {
	fs::path path;
	bool keep = false;

	~TemporaryFile() {
		if(!keep && !path.empty()) {
			std::error_code error;
			fs::remove(path, error);
		}
	}
};

std::string ns_string(NSString* value) {
	if(value == nil)
		return "Unknown Apple framework error";

	const char* text = [value UTF8String];
	return text != nullptr ? text : "Unknown Apple framework error";
}

std::string ns_error_details(NSError* error, unsigned depth) {
	if(error == nil)
		return "Unknown Apple framework error";

	std::string message =
		ns_string(error.localizedDescription);

	message += " [domain=" + ns_string(error.domain);
	message += ", code=" + std::to_string(error.code) + "]";

	if(error.localizedFailureReason != nil) {
		message += " Reason: ";
		message += ns_string(error.localizedFailureReason);
	}

	if(error.localizedRecoverySuggestion != nil) {
		message += " Recovery: ";
		message += ns_string(error.localizedRecoverySuggestion);
	}

	id underlying_value = error.userInfo[NSUnderlyingErrorKey];

	if(depth < 4 &&
		[underlying_value isKindOfClass:[NSError class]]) {
		message += " Underlying: ";
		message += ns_error_details(
			(NSError*)underlying_value,
			depth + 1
		);
	}

	return message;
}

std::string ns_error(NSError* error) {
	return ns_error_details(error, 0);
}

double calculate_video_bitrate(
	int width,
	int height,
	double fps,
	int crf
) {
	const double pixels_per_second =
		static_cast<double>(width) *
		static_cast<double>(height) *
		fps;

	const double quality_factor =
		std::pow(2.0, (29.0 - static_cast<double>(crf)) / 6.0);

	const double estimated_bitrate =
		(pixels_per_second / (1920.0 * 1080.0 * 30.0)) *
		5000000.0 *
		quality_factor;

	return std::clamp(
		estimated_bitrate,
		250000.0,
		40000000.0
	);
}

int even_dimension(double value) {
	if(!std::isfinite(value)
		|| value < 2.0
		|| value > static_cast<double>(std::numeric_limits<int>::max()))
		return 0;

	const int dimension = static_cast<int>(std::floor(value));
	return dimension & ~1;
}

Result make_error(
	const fs::path& input,
	const fs::path& output,
	const std::string& message,
	std::uintmax_t input_size = 0
) {
	Result result;
	result.status = Status::Error;
	result.media_type = MediaType::Video;
	result.input_path = input;
	result.output_path = output;
	result.input_size = input_size;
	result.error = message;
	return result;
}

fs::path create_temporary_path(const fs::path& output) {
	fs::path directory = output.parent_path();

	if(directory.empty())
		directory = fs::current_path();

	std::string pattern =
		(directory / ".mediaopt-ios-XXXXXX.mp4").string();

	std::vector<char> buffer(pattern.begin(), pattern.end());
	buffer.push_back('\0');

	const int descriptor = mkstemps(buffer.data(), 4);

	if(descriptor < 0)
		throw std::runtime_error("Could not create temporary output file.");

	close(descriptor);

	if(unlink(buffer.data()) != 0)
		throw std::system_error(
			errno,
			std::generic_category(),
			"Could not prepare temporary output path."
		);

	return fs::path(buffer.data());
}

bool append_video_frame(
	CMSampleBufferRef sample,
	AVAssetWriter* writer,
	AVAssetWriterInput* writer_input,
	AVAssetWriterInputPixelBufferAdaptor* adaptor,
	CIContext* context,
	int output_width,
	int output_height,
	CMTime& last_timestamp,
	CMTime minimum_interval,
	NSError** error
) {
	const CMTime timestamp =
		CMSampleBufferGetPresentationTimeStamp(sample);

	if(CMTIME_IS_NUMERIC(last_timestamp)) {
		const CMTime elapsed = CMTimeSubtract(timestamp, last_timestamp);

		if(CMTimeCompare(elapsed, minimum_interval) < 0)
			return true;
	}

	CVPixelBufferRef source =
		(CVPixelBufferRef)CMSampleBufferGetImageBuffer(sample);

	if(source == nullptr) {
		if(error != nullptr) {
			*error = [NSError errorWithDomain:@"mediaOptimizer"
				code:1
				userInfo:@{
					NSLocalizedDescriptionKey:
						@"Decoded video frame has no pixel buffer."
				}];
		}

		return false;
	}

	if(!writer_input.readyForMoreMediaData)
		NSLog(@"[mediaopt] VIDEO writer input is not ready; waiting.");

	while(!writer_input.readyForMoreMediaData) {
		if(writer.status != AVAssetWriterStatusWriting) {
			if(error != nullptr)
				*error = writer.error;
			return false;
		}

		usleep(1000);
	}

	NSLog(@"[mediaopt] VIDEO writer input ready.");

	CVPixelBufferPoolRef pool = adaptor.pixelBufferPool;

	if(pool == nullptr) {
		if(error != nullptr) {
			*error = [NSError errorWithDomain:@"mediaOptimizer"
				code:2
				userInfo:@{
					NSLocalizedDescriptionKey:
						@"Video encoder pixel buffer pool is unavailable."
				}];
		}

		return false;
	}

	CVPixelBufferRef destination = nullptr;

	const CVReturn allocation_status =
		CVPixelBufferPoolCreatePixelBuffer(
			kCFAllocatorDefault,
			pool,
			&destination
		);

	if(allocation_status != kCVReturnSuccess || destination == nullptr) {
		if(error != nullptr) {
			*error = [NSError errorWithDomain:@"mediaOptimizer"
				code:3
				userInfo:@{
					NSLocalizedDescriptionKey:
						@"Could not allocate an output pixel buffer."
				}];
		}

		return false;
	}

	CIImage* image = [CIImage imageWithCVPixelBuffer:source];
	const CGRect extent = image.extent;

	if(CGRectIsEmpty(extent) || extent.size.width <= 0.0 ||
		extent.size.height <= 0.0) {
		CVPixelBufferRelease(destination);

		if(error != nullptr) {
			*error = [NSError errorWithDomain:@"mediaOptimizer"
				code:4
				userInfo:@{
					NSLocalizedDescriptionKey:
						@"Decoded video frame has invalid dimensions."
				}];
		}

		return false;
	}

	const CGFloat scale_x =
		static_cast<CGFloat>(output_width) / extent.size.width;

	const CGFloat scale_y =
		static_cast<CGFloat>(output_height) / extent.size.height;

	image = [image imageByApplyingTransform:
		CGAffineTransformMakeTranslation(-extent.origin.x, -extent.origin.y)];

	image = [image imageByApplyingTransform:
		CGAffineTransformMakeScale(scale_x, scale_y)];

	NSLog(@"[mediaopt] VIDEO CoreImage render begin.");
	[context render:image
		toCVPixelBuffer:destination
		bounds:CGRectMake(0, 0, output_width, output_height)
		colorSpace:nil];
	NSLog(@"[mediaopt] VIDEO CoreImage render end.");

	const BOOL appended =
		[adaptor appendPixelBuffer:destination withPresentationTime:timestamp];

	CVPixelBufferRelease(destination);

	if(!appended) {
		if(error != nullptr)
			*error = writer.error;

		return false;
	}

	last_timestamp = timestamp;
	return true;
}

} // namespace

Result optimize_video(
	const fs::path& input,
	const fs::path& output,
	const VideoConfig& config
) {
	Result result;
	result.media_type = MediaType::Video;
	result.input_path = input;
	result.output_path = output;

	auto make_result_error = [&](const std::string& message) -> Result {
		return make_error(input, output, message, result.input_size);
	};

	TemporaryFile temporary;

	@autoreleasepool {
		try {
			if(!fs::exists(input) || !fs::is_regular_file(input))
				return make_result_error("Input file does not exist or is not a regular file.");

			const fs::path absolute_input = fs::absolute(input).lexically_normal();
			const fs::path absolute_output = fs::absolute(output).lexically_normal();

			if(absolute_input == absolute_output)
				return make_result_error("Input and output paths must be different.");

			if(!std::isfinite(config.max_fps)
				|| config.max_fps <= 0.0
				|| config.max_fps > 1000.0)
				return make_result_error("max_fps must be finite and between 0 and 1000.");

			if(config.max_width < 2 || config.max_height < 2)
				return make_result_error("Maximum video dimensions must be at least 2x2 pixels.");

			if(config.crf < 0 || config.crf > 51)
				return make_result_error("CRF must be between 0 and 51.");

			std::string extension = output.extension().string();

			std::transform(
				extension.begin(),
				extension.end(),
				extension.begin(),
				[](unsigned char character) {
					return static_cast<char>(std::tolower(character));
				}
			);

			if(extension != ".mp4")
				return make_result_error("iOS video output must use the .mp4 extension.");

			result.input_size = fs::file_size(input);

			if(result.input_size == 0)
				return make_result_error("Input video is empty.");

			const fs::path parent = output.parent_path();

			if(!parent.empty())
				fs::create_directories(parent);

			NSString* input_path =
				[NSString stringWithUTF8String:input.string().c_str()];

			NSString* temporary_path_string = nil;

			temporary.path = create_temporary_path(output);

			temporary_path_string =
				[NSString stringWithUTF8String:temporary.path.string().c_str()];

			if(input_path == nil || temporary_path_string == nil)
				return make_result_error("Could not convert a file path to a URL.");

			NSURL* input_url = [NSURL fileURLWithPath:input_path];
			NSURL* output_url = [NSURL fileURLWithPath:temporary_path_string];

			AVURLAsset* asset = [AVURLAsset URLAssetWithURL:input_url options:nil];
			NSArray<AVAssetTrack*>* video_tracks =
				[asset tracksWithMediaType:AVMediaTypeVideo];

			if(video_tracks.count == 0)
				return make_result_error("Input file contains no video track.");

			AVAssetTrack* video_track = video_tracks.firstObject;

			NSArray* video_descriptions = video_track.formatDescriptions;

			if(video_descriptions.count == 0)
				return make_result_error("Video format description is unavailable.");

			CMFormatDescriptionRef video_description =
				(__bridge CMFormatDescriptionRef)video_descriptions.firstObject;

			if(CMFormatDescriptionGetMediaSubType(video_description) !=
				kCMVideoCodecType_H264) {
				return make_result_error("Only H.264 input video is supported.");
			}

			NSArray<AVAssetTrack*>* audio_tracks =
				[asset tracksWithMediaType:AVMediaTypeAudio];

			AVAssetTrack* audio_track =
				audio_tracks.count > 0 ? audio_tracks.firstObject : nil;

			CMFormatDescriptionRef audio_description = nullptr;

			if(audio_track != nil) {
				NSArray* audio_descriptions = audio_track.formatDescriptions;

				if(audio_descriptions.count == 0)
					return make_result_error("Audio format description is unavailable.");

				audio_description =
					(__bridge CMFormatDescriptionRef)audio_descriptions.firstObject;

				if(CMFormatDescriptionGetMediaSubType(audio_description) !=
					kAudioFormatMPEG4AAC) {
					return make_result_error("Only AAC audio passthrough is supported.");
				}
			}

			const CGSize natural_size = video_track.naturalSize;
			const CGRect transformed_bounds = CGRectApplyAffineTransform(
				CGRectMake(0, 0, natural_size.width, natural_size.height),
				video_track.preferredTransform
			);

			const double display_width = std::abs(transformed_bounds.size.width);
			const double display_height = std::abs(transformed_bounds.size.height);

			if(!std::isfinite(natural_size.width)
				|| !std::isfinite(natural_size.height)
				|| !std::isfinite(display_width)
				|| !std::isfinite(display_height)
				|| natural_size.width <= 0.0
				|| natural_size.height <= 0.0
				|| display_width <= 0.0
				|| display_height <= 0.0)
				return make_result_error("Input video dimensions are invalid.");

			const double scale = std::min({
				1.0,
				static_cast<double>(config.max_width) / display_width,
				static_cast<double>(config.max_height) / display_height
			});

			const int output_width =
				even_dimension(natural_size.width * scale);

			const int output_height =
				even_dimension(natural_size.height * scale);

			if(output_width < 2 || output_height < 2)
				return make_result_error("Maximum dimensions must allow at least 2x2 output pixels.");

			const double bitrate = calculate_video_bitrate(
				output_width,
				output_height,
				config.max_fps,
				config.crf
			);

			NSError* error = nil;

			AVAssetReader* reader =
				[[AVAssetReader alloc] initWithAsset:asset error:&error];

			if(reader == nil)
				return make_result_error(ns_error(error));

			AVAssetWriter* writer =
				[[AVAssetWriter alloc] initWithURL:output_url
					fileType:AVFileTypeMPEG4
					error:&error];

			if(writer == nil)
				return make_result_error(ns_error(error));

			NSDictionary* reader_video_settings = @{
				(id)kCVPixelBufferPixelFormatTypeKey:
					@(kCVPixelFormatType_32BGRA)
			};

			AVAssetReaderTrackOutput* video_output =
				[[AVAssetReaderTrackOutput alloc]
					initWithTrack:video_track
					outputSettings:reader_video_settings];

			video_output.alwaysCopiesSampleData = NO;

			if(![reader canAddOutput:video_output])
				return make_result_error("Could not add the video reader output.");

			[reader addOutput:video_output];

			NSDictionary* compression_properties = @{
				AVVideoAverageBitRateKey: @(static_cast<NSInteger>(bitrate)),
				AVVideoExpectedSourceFrameRateKey:
					@(static_cast<NSInteger>(std::ceil(config.max_fps))),
				AVVideoMaxKeyFrameIntervalKey:
					@(static_cast<NSInteger>(std::ceil(config.max_fps * 2.0))),
				AVVideoAllowFrameReorderingKey: @NO
			};

			NSDictionary* video_settings = @{
				AVVideoCodecKey: AVVideoCodecTypeH264,
				AVVideoWidthKey: @(output_width),
				AVVideoHeightKey: @(output_height),
				AVVideoCompressionPropertiesKey: compression_properties
			};

			AVAssetWriterInput* video_input =
				[[AVAssetWriterInput alloc]
					initWithMediaType:AVMediaTypeVideo
					outputSettings:video_settings];

			video_input.expectsMediaDataInRealTime = NO;
			video_input.transform = video_track.preferredTransform;

			NSDictionary* pixel_buffer_attributes = @{
				(id)kCVPixelBufferPixelFormatTypeKey:
					@(kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange),
				(id)kCVPixelBufferWidthKey: @(output_width),
				(id)kCVPixelBufferHeightKey: @(output_height),
				(id)kCVPixelBufferCGImageCompatibilityKey: @YES,
				(id)kCVPixelBufferCGBitmapContextCompatibilityKey: @YES
			};

			AVAssetWriterInputPixelBufferAdaptor* adaptor =
				[[AVAssetWriterInputPixelBufferAdaptor alloc]
					initWithAssetWriterInput:video_input
					sourcePixelBufferAttributes:pixel_buffer_attributes];

			if(![writer canAddInput:video_input])
				return make_result_error("Could not add the video writer input.");

			[writer addInput:video_input];

			AVAssetReaderTrackOutput* audio_output = nil;
			AVAssetWriterInput* audio_input = nil;

			if(audio_track != nil) {
				audio_output =
					[[AVAssetReaderTrackOutput alloc]
						initWithTrack:audio_track
						outputSettings:nil];

				audio_output.alwaysCopiesSampleData = NO;

				if(![reader canAddOutput:audio_output])
					return make_result_error("Could not add the AAC reader output.");

				[reader addOutput:audio_output];

				audio_input =
					[[AVAssetWriterInput alloc]
						initWithMediaType:AVMediaTypeAudio
						outputSettings:nil
						sourceFormatHint:audio_description];

				audio_input.expectsMediaDataInRealTime = NO;

				if(![writer canAddInput:audio_input])
					return make_result_error("Could not add the AAC writer input.");

				[writer addInput:audio_input];
			}

			NSLog(@"[mediaopt] READER startReading begin.");
			if(![reader startReading])
				return make_result_error(ns_error(reader.error));
			NSLog(@"[mediaopt] READER startReading complete.");

			NSLog(@"[mediaopt] WRITER startWriting begin.");
			if(![writer startWriting]) {
				[reader cancelReading];
				return make_result_error(ns_error(writer.error));
			}
			NSLog(@"[mediaopt] WRITER startWriting complete.");

			[writer startSessionAtSourceTime:kCMTimeZero];
			NSLog(@"[mediaopt] WRITER session started.");

			CIContext* context =
				[CIContext contextWithOptions:@{
					kCIContextUseSoftwareRenderer: @NO
				}];

			CMTime last_timestamp = kCMTimeInvalid;
			const CMTime minimum_interval =
				CMTimeMakeWithSeconds(1.0 / config.max_fps, 60000);

			bool video_ok = true;
			NSUInteger video_frame_count = 0;

			while(true) {
				NSLog(@"[mediaopt] VIDEO read begin, frame=%lu.",
					(unsigned long)(video_frame_count + 1));

				CMSampleBufferRef sample = [video_output copyNextSampleBuffer];

				if(sample == nullptr) {
					NSLog(@"[mediaopt] VIDEO read returned null; reader_status=%ld.",
						(long)reader.status);
					break;
				}

				++video_frame_count;
				NSLog(@"[mediaopt] VIDEO read complete, frame=%lu.",
					(unsigned long)video_frame_count);

				NSError* append_error = nil;
				NSLog(@"[mediaopt] VIDEO append begin, frame=%lu.",
					(unsigned long)video_frame_count);

				video_ok = append_video_frame(
					sample,
					writer,
					video_input,
					adaptor,
					context,
					output_width,
					output_height,
					last_timestamp,
					minimum_interval,
					&append_error
				);

				NSLog(@"[mediaopt] VIDEO append end, frame=%lu, success=%d.",
					(unsigned long)video_frame_count, video_ok ? 1 : 0);

				CFRelease(sample);

				if(!video_ok) {
					[reader cancelReading];
					[writer cancelWriting];

					return make_result_error(append_error != nil
							? ns_error(append_error)
							: ns_error(writer.error)
					);
				}
			}

			NSLog(@"[mediaopt] VIDEO processing complete; frames=%lu.",
				(unsigned long)video_frame_count);
			[video_input markAsFinished];
			NSLog(@"[mediaopt] VIDEO input marked finished.");

			if(reader.status == AVAssetReaderStatusFailed) {
				[writer cancelWriting];
				return make_result_error(ns_error(reader.error));
			}

			if(audio_output != nil && audio_input != nil) {
				NSLog(@"[mediaopt] AUDIO processing begin.");
				NSUInteger audio_sample_count = 0;

				while(true) {
					if(!audio_input.readyForMoreMediaData)
						NSLog(@"[mediaopt] AUDIO writer input is not ready; waiting.");

					while(!audio_input.readyForMoreMediaData) {
						if(writer.status != AVAssetWriterStatusWriting) {
							[reader cancelReading];
							[writer cancelWriting];
							return make_result_error(ns_error(writer.error));
						}

						usleep(1000);
					}

					NSLog(@"[mediaopt] AUDIO read begin, sample=%lu.",
						(unsigned long)(audio_sample_count + 1));

					CMSampleBufferRef sample =
						[audio_output copyNextSampleBuffer];

					if(sample == nullptr) {
						NSLog(@"[mediaopt] AUDIO read returned null; reader_status=%ld.",
							(long)reader.status);
						break;
					}

					++audio_sample_count;
					NSLog(@"[mediaopt] AUDIO read complete, sample=%lu.",
						(unsigned long)audio_sample_count);

					const BOOL appended =
						[audio_input appendSampleBuffer:sample];

					CFRelease(sample);

					NSLog(@"[mediaopt] AUDIO append end, sample=%lu, success=%d.",
						(unsigned long)audio_sample_count, appended ? 1 : 0);

					if(!appended) {
						[reader cancelReading];
						[writer cancelWriting];
						return make_result_error(ns_error(writer.error));
					}
				}

				NSLog(@"[mediaopt] AUDIO processing complete; samples=%lu.",
					(unsigned long)audio_sample_count);
				[audio_input markAsFinished];
				NSLog(@"[mediaopt] AUDIO input marked finished.");
			}

			if(reader.status == AVAssetReaderStatusFailed) {
				[writer cancelWriting];
				return make_result_error(ns_error(reader.error));
			}

			dispatch_semaphore_t semaphore =
				dispatch_semaphore_create(0);

			NSLog(@"[mediaopt] WRITER finishWriting begin.");
			[writer finishWritingWithCompletionHandler:^{
				NSLog(@"[mediaopt] WRITER finishWriting callback; status=%ld.",
					(long)writer.status);
				dispatch_semaphore_signal(semaphore);
			}];

			NSLog(@"[mediaopt] WRITER waiting for finishWriting callback.");
			dispatch_semaphore_wait(
				semaphore,
				DISPATCH_TIME_FOREVER
			);
			NSLog(@"[mediaopt] WRITER finishWriting wait complete; status=%ld.",
				(long)writer.status);

			if(writer.status != AVAssetWriterStatusCompleted)
				return make_result_error(ns_error(writer.error));

			if(!fs::exists(temporary.path))
				return make_result_error("Encoder did not produce an output file.");

			result.output_size = fs::file_size(temporary.path);

			if(result.output_size >= result.input_size) {
				result.status = Status::OriginalKept;
				result.output_path = input;
				result.output_size = result.input_size;
				result.reason = "Original retained because the optimized video was not smaller.";
				return result;
			}

			std::error_code rename_error;
			fs::rename(temporary.path, output, rename_error);

			if(rename_error)
				return make_result_error("Could not move the optimized video into place: " +
					rename_error.message());

			temporary.keep = true;

			result.status = Status::Optimized;
			result.output_path = output;
			result.reason = "Video successfully optimized with VideoToolbox.";

			return result;
		}
		catch(const std::exception& exception) {
			return make_result_error(exception.what());
		}
		catch(...) {
			return make_result_error("Unknown error while optimizing video.");
		}
	}
}

} // namespace mediaopt
