#include "mediaOptimizer/video_optimizer.hpp"

#include <media/NdkMediaCodec.h>
#include <media/NdkMediaExtractor.h>
#include <media/NdkMediaFormat.h>
#include <media/NdkMediaMuxer.h>

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fcntl.h>
#include <limits>
#include <memory>
#include <stdexcept>
#include <string>
#include <system_error>
#include <unistd.h>
#include <utility>
#include <vector>

namespace mediaopt {
namespace fs = std::filesystem;

namespace {

constexpr int kMinimumCrf = 0;
constexpr int kMaximumCrf = 51;

constexpr int kMinimumVideoBitrate = 250000;
constexpr int kMaximumVideoBitrate = 40000000;

constexpr int64_t kCodecTimeoutUs = 10000;
constexpr size_t kMaximumCompressedPacketSize = 64 * 1024 * 1024;

int calculate_video_bitrate(
	int width,
	int height,
	double fps,
	int crf
) {
	if (
		width <= 0
		|| height <= 0
		|| !std::isfinite(fps)
		|| fps <= 0.0
		|| crf < kMinimumCrf
		|| crf > kMaximumCrf
	) {
		throw std::runtime_error(
			"Impossible de calculer le débit vidéo cible."
		);
	}

	const double pixels_per_second =
		static_cast<double>(width)
		* static_cast<double>(height)
		* fps;

	const double quality_factor =
		std::pow(
			2.0,
			(29.0 - static_cast<double>(crf)) / 6.0
		);

	const double estimated_bitrate =
		(pixels_per_second / (1920.0 * 1080.0 * 30.0))
		* 5000000.0
		* quality_factor;

	return static_cast<int>(
		std::clamp(
			estimated_bitrate,
			static_cast<double>(kMinimumVideoBitrate),
			static_cast<double>(kMaximumVideoBitrate)
		)
	);
}


void require_status(
	media_status_t status,
	const char* message
) {
	if (status != AMEDIA_OK) {
		throw std::runtime_error(message);
	}
}

struct MediaCodecDeleter {
	void operator()(AMediaCodec* codec) const {
		if (codec == nullptr) {
			return;
		}

		AMediaCodec_stop(codec);
		AMediaCodec_delete(codec);
	}
};

struct MediaFormatDeleter {
	void operator()(AMediaFormat* format) const {
		if (format != nullptr) {
			AMediaFormat_delete(format);
		}
	}
};

using MediaCodecPtr =
	std::unique_ptr<AMediaCodec, MediaCodecDeleter>;

using MediaFormatPtr =
	std::unique_ptr<AMediaFormat, MediaFormatDeleter>;

struct TemporaryFile {
	fs::path path;
	int fd = -1;

	~TemporaryFile() {
		if (fd >= 0) {
			close(fd);
		}

		if (!path.empty()) {
			std::error_code ec;
			fs::remove(path, ec);
		}
	}

	TemporaryFile(const TemporaryFile&) = delete;
	TemporaryFile& operator=(const TemporaryFile&) = delete;

	TemporaryFile() = default;

	TemporaryFile(TemporaryFile&& other) noexcept
		: path(std::move(other.path)),
		  fd(other.fd) {
		other.fd = -1;
		other.path.clear();
	}

	TemporaryFile& operator=(TemporaryFile&&) = delete;
};

TemporaryFile create_temporary_file(const fs::path& output) {
	const fs::path parent = output.parent_path().empty()
		? fs::current_path()
		: output.parent_path();

	const std::string pattern =
		(parent / (output.stem().string() + ".mediaopt-XXXXXX.mp4"))
		.string();

	std::vector<char> writable_pattern(
		pattern.begin(),
		pattern.end()
	);

	writable_pattern.push_back('\0');

	TemporaryFile temporary;

	temporary.fd = mkstemps(
		writable_pattern.data(),
		4
	);

	if (temporary.fd < 0) {
		throw std::runtime_error(
			"Impossible de créer le fichier vidéo temporaire."
		);
	}

	temporary.path = writable_pattern.data();

	return temporary;
}

int find_track(
	AMediaExtractor* extractor,
	const char* wanted_mime
) {
	const size_t count =
		AMediaExtractor_getTrackCount(extractor);

	for (size_t i = 0; i < count; ++i) {
		AMediaFormat* format =
			AMediaExtractor_getTrackFormat(extractor, i);

		if (format == nullptr) {
			continue;
		}

		const char* mime = nullptr;

		const bool matches =
			AMediaFormat_getString(
				format,
				AMEDIAFORMAT_KEY_MIME,
				&mime
			)
			&& mime != nullptr
			&& std::string(mime) == wanted_mime;

		AMediaFormat_delete(format);

		if (matches) {
			return static_cast<int>(i);
		}
	}


	return -1;
}

struct DecodedFrame {
	std::vector<uint8_t> data;
	int64_t presentation_time_us = 0;
};

struct DecodedVideoFormat {
	int32_t color_format = 0;
	int32_t stride = 0;
	int32_t slice_height = 0;
};

template <typename FrameCallback>
void decode_video_track(
	AMediaExtractor* extractor,
	AMediaCodec* decoder,
	DecodedVideoFormat& output_format,
	FrameCallback&& on_frame
) {
	bool input_eos = false;
	bool output_eos = false;
	bool format_ready = false;
	int64_t last_presentation_time = 0;
	int idle_cycles = 0;
	size_t decoded_frames = 0;

	while (!output_eos) {
		bool made_progress = false;

		if (!input_eos) {
			const ssize_t input_index =
				AMediaCodec_dequeueInputBuffer(
					decoder,
					kCodecTimeoutUs
				);

			if (input_index >= 0) {
				size_t input_capacity = 0;
				uint8_t* input_buffer =
					AMediaCodec_getInputBuffer(
						decoder,
						static_cast<size_t>(input_index),
						&input_capacity
					);

				if (input_buffer == nullptr || input_capacity == 0) {
					throw std::runtime_error(
						"Buffer d'entrée du décodeur invalide."
					);
				}

				const ssize_t sample_size =
					AMediaExtractor_readSampleData(
						extractor,
						input_buffer,
						input_capacity
					);

				if (sample_size < 0) {
					require_status(
						AMediaCodec_queueInputBuffer(
							decoder,
							static_cast<size_t>(input_index),
							0,
							0,
							static_cast<uint64_t>(last_presentation_time),
							AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM
						),
						"Impossible d'envoyer EOS au décodeur."
					);
					input_eos = true;
				} else {
					const int64_t timestamp =
						AMediaExtractor_getSampleTime(extractor);

					if (timestamp < 0) {
						throw std::runtime_error(
							"Timestamp vidéo invalide."
						);
					}

					require_status(
						AMediaCodec_queueInputBuffer(
							decoder,
							static_cast<size_t>(input_index),
							0,
							static_cast<size_t>(sample_size),
							static_cast<uint64_t>(timestamp),
							0
						),
						"Impossible d'envoyer un paquet au décodeur."
					);

					last_presentation_time = timestamp;
					AMediaExtractor_advance(extractor);
				}

				made_progress = true;
			}
		}

		AMediaCodecBufferInfo info{};
		const ssize_t output_index =
			AMediaCodec_dequeueOutputBuffer(
				decoder,
				&info,
				kCodecTimeoutUs
			);

		if (output_index >= 0) {
			const size_t index = static_cast<size_t>(output_index);
			DecodedFrame frame;
			bool has_frame = false;

			if (info.size > 0) {
				size_t capacity = 0;
				uint8_t* buffer =
					AMediaCodec_getOutputBuffer(
						decoder,
						index,
						&capacity
					);

				const uint64_t buffer_end =
					static_cast<uint64_t>(info.offset)
					+ static_cast<uint64_t>(info.size);

				if (
					buffer == nullptr
					|| info.offset < 0
					|| info.size < 0
					|| buffer_end > capacity
				) {
					AMediaCodec_releaseOutputBuffer(
						decoder, index, false
					);
					throw std::runtime_error(
						"Buffer de sortie du décodeur invalide."
					);
				}

				if (!format_ready) {
					AMediaCodec_releaseOutputBuffer(
						decoder, index, false
					);
					throw std::runtime_error(
						"Le format YUV du décodeur est indisponible."
					);
				}

				frame.data.assign(
					buffer + info.offset,
					buffer + info.offset + info.size
				);
				frame.presentation_time_us =
					info.presentationTimeUs;
				has_frame = true;
			}

			output_eos =
				(info.flags
					& AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM) != 0;

			require_status(
				AMediaCodec_releaseOutputBuffer(
					decoder, index, false
				),
				"Impossible de libérer le buffer du décodeur."
			);

			if (has_frame) {
				on_frame(std::move(frame), output_format);
				++decoded_frames;
			}

			made_progress = true;
		} else if (
			output_index == AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED
		) {
			AMediaFormat* format =
				AMediaCodec_getOutputFormat(decoder);

			if (format == nullptr) {
				throw std::runtime_error(
					"Impossible de récupérer le format YUV."
				);
			}

			const bool valid =
				AMediaFormat_getInt32(
					format,
					AMEDIAFORMAT_KEY_COLOR_FORMAT,
					&output_format.color_format
				)
				&& AMediaFormat_getInt32(
					format,
					AMEDIAFORMAT_KEY_STRIDE,
					&output_format.stride
				)
				&& AMediaFormat_getInt32(
					format,
					"slice-height",
					&output_format.slice_height
				);

			AMediaFormat_delete(format);

			if (!valid) {
				throw std::runtime_error(
					"Le décodeur ne fournit pas les informations YUV nécessaires."
				);
			}

			format_ready = true;
			made_progress = true;
		} else if (
			output_index != AMEDIACODEC_INFO_TRY_AGAIN_LATER
			&& output_index != AMEDIACODEC_INFO_OUTPUT_BUFFERS_CHANGED
		) {
			throw std::runtime_error(
				"Erreur pendant le décodage vidéo."
			);
		}

		if (made_progress) {
			idle_cycles = 0;
		} else if (++idle_cycles > 12000) {
			throw std::runtime_error(
				"Le décodeur ne progresse plus."
			);
		}
	}

	if (decoded_frames == 0) {
		throw std::runtime_error(
			"Aucune frame vidéo décodée."
		);
	}
}

std::vector<uint8_t> convert_frame_to_nv12(
	const DecodedFrame& frame,
	int source_width,
	int source_height,
	const DecodedVideoFormat& format,
	int output_width,
	int output_height
) {
	constexpr int kYuv420Planar = 19;
	constexpr int kYuv420SemiPlanar = 21;

	if (
		source_width <= 0
		|| source_height <= 0
		|| output_width <= 0
		|| output_height <= 0
		|| (output_width & 1) != 0
		|| (output_height & 1) != 0
		|| format.stride < source_width
		|| format.slice_height < source_height
	) {
		throw std::runtime_error(
			"Dimensions ou alignement YUV invalides."
		);
	}

	if (
		format.color_format != kYuv420Planar
		&& format.color_format != kYuv420SemiPlanar
	) {
		throw std::runtime_error(
			"Format YUV du décodeur non pris en charge. "
			"Formats acceptés : YUV420 planar et semi-planar."
		);
	}

	const std::uint64_t y_size =
		static_cast<std::uint64_t>(format.stride)
		* format.slice_height;

	const std::uint64_t chroma_stride =
		(static_cast<std::uint64_t>(format.stride) + 1) / 2;

	const std::uint64_t chroma_slice =
		(static_cast<std::uint64_t>(format.slice_height) + 1) / 2;

	const std::uint64_t chroma_plane_size =
		chroma_stride * chroma_slice;

	const std::uint64_t required_size =
		format.color_format == kYuv420Planar
			? y_size + 2 * chroma_plane_size
			: y_size
				+ static_cast<std::uint64_t>(format.stride)
				* chroma_slice;

	if (
		required_size > frame.data.size()
		|| required_size > std::numeric_limits<size_t>::max()
	) {
		throw std::runtime_error(
			"Le buffer décodé est trop petit pour son format YUV."
		);
	}

	const std::uint64_t output_y_size =
		static_cast<std::uint64_t>(output_width)
		* output_height;

	const std::uint64_t output_size =
		output_y_size + output_y_size / 2;

	if (output_size > std::numeric_limits<size_t>::max()) {
		throw std::runtime_error(
			"Taille de frame NV12 trop importante."
		);
	}

	std::vector<uint8_t> output(
		static_cast<size_t>(output_size)
	);

	const uint8_t* source_y = frame.data.data();
	const uint8_t* source_u = frame.data.data() + y_size;
	const uint8_t* source_v =
		format.color_format == kYuv420Planar
			? source_u + chroma_plane_size
			: nullptr;

	// Conversion et redimensionnement du plan Y.
	for (int y = 0; y < output_height; ++y) {
		const int source_row = std::min(
			source_height - 1,
			static_cast<int>(
				static_cast<std::int64_t>(y)
				* source_height / output_height
			)
		);

		for (int x = 0; x < output_width; ++x) {
			const int source_column = std::min(
				source_width - 1,
				static_cast<int>(
					static_cast<std::int64_t>(x)
					* source_width / output_width
				)
			);

			output[
				static_cast<size_t>(y) * output_width + x
			] = source_y[
				static_cast<size_t>(source_row)
				* format.stride + source_column
			];
		}
	}

	// Conversion des plans chroma U/V vers UV entrelacés (NV12).
	uint8_t* output_uv =
		output.data() + output_y_size;

	for (int y = 0; y < output_height / 2; ++y) {
		const int source_pixel_y = std::min(
			source_height - 1,
			static_cast<int>(
				static_cast<std::int64_t>(2 * y)
				* source_height / output_height
			)
		);

		const int source_chroma_y = source_pixel_y / 2;

		for (int x = 0; x < output_width / 2; ++x) {
			const int source_pixel_x = std::min(
				source_width - 1,
				static_cast<int>(
					static_cast<std::int64_t>(2 * x)
					* source_width / output_width
				)
			);

			const int source_chroma_x = source_pixel_x / 2;

			uint8_t u = 0;
			uint8_t v = 0;

			if (format.color_format == kYuv420Planar) {
				const size_t chroma_index =
					static_cast<size_t>(source_chroma_y)
					* chroma_stride + source_chroma_x;

				u = source_u[chroma_index];
				v = source_v[chroma_index];
			} else {
				const size_t chroma_index =
					static_cast<size_t>(source_chroma_y)
					* format.stride
					+ static_cast<size_t>(source_chroma_x) * 2;

				u = source_u[chroma_index];
				v = source_u[chroma_index + 1];
			}

			const size_t output_index =
				static_cast<size_t>(y) * output_width
				+ static_cast<size_t>(x) * 2;

			output_uv[output_index] = u;
			output_uv[output_index + 1] = v;
		}
	}

	return output;
}


struct EncodedPacket {
	std::vector<uint8_t> data;
	int64_t presentation_time_us = 0;
	uint32_t flags = 0;
};

void drain_encoder_output(
	AMediaCodec* encoder,
	std::vector<EncodedPacket>& packets,
	MediaFormatPtr& output_format,
	bool wait_for_output,
	bool& output_eos
) {
	constexpr uint64_t kMaximumEncodedMemory =
		512ULL * 1024ULL * 1024ULL;

	while (!output_eos) {
		AMediaCodecBufferInfo info{};
		const ssize_t output_index =
			AMediaCodec_dequeueOutputBuffer(
				encoder,
				&info,
				wait_for_output ? kCodecTimeoutUs : 0
			);

		if (output_index >= 0) {
			const size_t index =
				static_cast<size_t>(output_index);

			if (info.size > 0) {
				size_t capacity = 0;
				uint8_t* buffer =
					AMediaCodec_getOutputBuffer(
						encoder,
						index,
						&capacity
					);

				const uint64_t buffer_end =
					static_cast<uint64_t>(info.offset)
					+ static_cast<uint64_t>(info.size);

				if (
					buffer == nullptr
					|| info.offset < 0
					|| info.size < 0
					|| buffer_end > capacity
				) {
					AMediaCodec_releaseOutputBuffer(
						encoder, index, false
					);
					throw std::runtime_error(
						"Buffer de sortie de l'encodeur invalide."
					);
				}

				if (
					(info.flags
						& AMEDIACODEC_BUFFER_FLAG_CODEC_CONFIG) == 0
				) {
					uint64_t current_memory = 0;

					for (const EncodedPacket& packet : packets) {
						current_memory += packet.data.size();
					}

					if (
						static_cast<size_t>(info.size)
							> kMaximumCompressedPacketSize
						|| current_memory
							+ static_cast<uint64_t>(info.size)
							> kMaximumEncodedMemory
					) {
						AMediaCodec_releaseOutputBuffer(
							encoder, index, false
						);
						throw std::runtime_error(
							"Les paquets encodés dépassent la limite mémoire."
						);
					}

					EncodedPacket packet;
					packet.data.assign(
						buffer + info.offset,
						buffer + info.offset + info.size
					);
					packet.presentation_time_us =
						info.presentationTimeUs;
					packet.flags = info.flags
						& ~AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM;

					packets.push_back(std::move(packet));
				}
			}

			output_eos =
				(info.flags
					& AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM) != 0;

			require_status(
				AMediaCodec_releaseOutputBuffer(
					encoder, index, false
				),
				"Impossible de libérer le buffer de l'encodeur."
			);
			continue;
		}

		if (output_index == AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED) {
			AMediaFormat* format =
				AMediaCodec_getOutputFormat(encoder);

			if (format == nullptr) {
				throw std::runtime_error(
					"Impossible de récupérer le format H.264 encodé."
				);
			}

			output_format.reset(format);
			continue;
		}

		if (
			output_index == AMEDIACODEC_INFO_TRY_AGAIN_LATER
			|| output_index == AMEDIACODEC_INFO_OUTPUT_BUFFERS_CHANGED
		) {
			return;
		}

		throw std::runtime_error(
			"Erreur pendant la récupération des paquets H.264."
		);
	}
}

void submit_frame_to_encoder(
	AMediaCodec* encoder,
	const std::vector<uint8_t>& frame,
	int64_t timestamp,
	std::vector<EncodedPacket>& packets,
	MediaFormatPtr& output_format
) {
	if (frame.empty()) {
		throw std::runtime_error(
			"Impossible d'envoyer une frame NV12 vide."
		);
	}

	bool output_eos = false;

	for (int idle_cycles = 0; idle_cycles < 12000; ++idle_cycles) {
		const ssize_t input_index =
			AMediaCodec_dequeueInputBuffer(
				encoder,
				kCodecTimeoutUs
			);

		if (input_index >= 0) {
			size_t capacity = 0;
			uint8_t* buffer =
				AMediaCodec_getInputBuffer(
					encoder,
					static_cast<size_t>(input_index),
					&capacity
				);

			if (buffer == nullptr || frame.size() > capacity) {
				throw std::runtime_error(
					"Une frame NV12 dépasse la capacité du buffer encodeur."
				);
			}

			std::copy(
				frame.begin(),
				frame.end(),
				buffer
			);

			require_status(
				AMediaCodec_queueInputBuffer(
					encoder,
					static_cast<size_t>(input_index),
					0,
					frame.size(),
					static_cast<uint64_t>(timestamp),
					0
				),
				"Impossible d'envoyer une frame à l'encodeur."
			);

			drain_encoder_output(
				encoder, packets, output_format, false, output_eos
			);

			if (output_eos) {
				throw std::runtime_error(
					"L'encodeur a terminé avant la fin des frames."
				);
			}

			return;
		}

		drain_encoder_output(
			encoder, packets, output_format, true, output_eos
		);

		if (output_eos) {
			throw std::runtime_error(
				"L'encodeur a terminé avant la fin des frames."
			);
		}
	}

	throw std::runtime_error(
		"L'encodeur ne libère aucun buffer d'entrée."
	);
}

void finish_encoder(
	AMediaCodec* encoder,
	std::vector<EncodedPacket>& packets,
	MediaFormatPtr& output_format,
	int64_t last_timestamp
) {
	bool output_eos = false;
	bool input_eos = false;

	for (int idle_cycles = 0; idle_cycles < 12000 && !input_eos; ++idle_cycles) {
		const ssize_t input_index =
			AMediaCodec_dequeueInputBuffer(
				encoder,
				kCodecTimeoutUs
			);

		if (input_index >= 0) {
			require_status(
				AMediaCodec_queueInputBuffer(
					encoder,
					static_cast<size_t>(input_index),
					0,
					0,
					static_cast<uint64_t>(last_timestamp),
					AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM
				),
				"Impossible d'envoyer EOS à l'encodeur."
			);
			input_eos = true;
		} else {
			drain_encoder_output(
				encoder, packets, output_format, true, output_eos
			);
		}
	}

	if (!input_eos) {
		throw std::runtime_error(
			"Impossible de terminer l'entrée de l'encodeur."
		);
	}

	for (int idle_cycles = 0; idle_cycles < 12000 && !output_eos; ++idle_cycles) {
		drain_encoder_output(
			encoder, packets, output_format, true, output_eos
		);
	}

	if (!output_eos || !output_format || packets.empty()) {
		throw std::runtime_error(
			"L'encodeur H.264 n'a pas produit une sortie complète."
		);
	}
}

struct AudioPacket {
	std::vector<uint8_t> data;
	int64_t presentation_time_us = 0;
	uint32_t flags = 0;
};

struct MuxerGuard {
	AMediaMuxer* muxer = nullptr;
	bool started = false;

	~MuxerGuard() {
		if (muxer != nullptr) {
			if (started) {
				AMediaMuxer_stop(muxer);
			}

			AMediaMuxer_delete(muxer);
		}
	}
};

int find_audio_track(AMediaExtractor* extractor) {
	const size_t count =
		AMediaExtractor_getTrackCount(extractor);

	for (size_t i = 0; i < count; ++i) {
		AMediaFormat* format =
			AMediaExtractor_getTrackFormat(extractor, i);

		if (format == nullptr) {
			continue;
		}

		const char* mime = nullptr;

		const bool is_audio =
			AMediaFormat_getString(
				format,
				AMEDIAFORMAT_KEY_MIME,
				&mime
			)
			&& mime != nullptr
			&& std::string(mime).rfind("audio/", 0) == 0;

		AMediaFormat_delete(format);

		if (is_audio) {
			return static_cast<int>(i);
		}
	}

	return -1;
}

bool extract_aac_audio(
	const fs::path& input,
	std::vector<AudioPacket>& packets,
	MediaFormatPtr& audio_format
) {
	const int fd = open(
		input.c_str(),
		O_RDONLY | O_CLOEXEC
	);

	if (fd < 0) {
		throw std::runtime_error(
			"Impossible d'ouvrir la source audio."
		);
	}

	AMediaExtractor* raw_extractor =
		AMediaExtractor_new();

	if (raw_extractor == nullptr) {
		close(fd);
		throw std::runtime_error(
			"Impossible de créer l'extracteur audio."
		);
	}

	std::unique_ptr<
		AMediaExtractor,
		decltype(&AMediaExtractor_delete)
	> extractor(raw_extractor, AMediaExtractor_delete);

	const std::uintmax_t input_size =
		fs::file_size(input);

	const media_status_t source_status =
		AMediaExtractor_setDataSourceFd(
			extractor.get(),
			fd,
			0,
			static_cast<off64_t>(input_size)
		);

	close(fd);

	require_status(
		source_status,
		"Impossible d'ouvrir le conteneur pour extraire l'audio."
	);

	const int track = find_audio_track(extractor.get());

	if (track < 0) {
		return false;
	}

	audio_format.reset(
		AMediaExtractor_getTrackFormat(
			extractor.get(),
			static_cast<size_t>(track)
		)
	);

	if (!audio_format) {
		throw std::runtime_error(
			"Impossible de lire le format de la piste audio."
		);
	}

	const char* mime = nullptr;

	if (
		!AMediaFormat_getString(
			audio_format.get(),
			AMEDIAFORMAT_KEY_MIME,
			&mime
		)
		|| mime == nullptr
		|| std::string(mime) != "audio/mp4a-latm"
	) {
		throw std::runtime_error(
			"Audio non pris en charge : seule la piste AAC peut "
			"être copiée dans le MP4."
		);
	}

	require_status(
		AMediaExtractor_selectTrack(
			extractor.get(),
			static_cast<size_t>(track)
		),
		"Impossible de sélectionner la piste AAC."
	);

	constexpr size_t kAudioBufferSize =
		4 * 1024 * 1024;

	constexpr std::uint64_t kMaximumAudioMemory =
		512ULL * 1024ULL * 1024ULL;

	std::vector<uint8_t> buffer(kAudioBufferSize);
	std::uint64_t total_memory = 0;

	while (true) {
		const int64_t timestamp =
			AMediaExtractor_getSampleTime(extractor.get());

		if (timestamp < 0) {
			break;
		}

		const ssize_t sample_size =
			AMediaExtractor_readSampleData(
				extractor.get(),
				buffer.data(),
				buffer.size()
			);

		if (sample_size < 0) {
			break;
		}

		if (sample_size == 0) {
			AMediaExtractor_advance(extractor.get());
			continue;
		}

		if (
			static_cast<std::uint64_t>(sample_size)
				> kMaximumCompressedPacketSize
			|| total_memory
				+ static_cast<std::uint64_t>(sample_size)
				> kMaximumAudioMemory
		) {
			throw std::runtime_error(
				"La piste AAC dépasse la limite mémoire de 512 MiB."
			);
		}

		AudioPacket packet;

		packet.data.assign(
			buffer.begin(),
			buffer.begin() + sample_size
		);

		packet.presentation_time_us = timestamp;
		packet.flags =
			AMediaExtractor_getSampleFlags(extractor.get());

		total_memory += packet.data.size();
		packets.push_back(std::move(packet));

		if (!AMediaExtractor_advance(extractor.get())) {
			break;
		}
	}

	return true;
}

struct MuxPacketReference {
	int64_t timestamp = 0;
	size_t index = 0;
	bool video = false;
};

void mux_optimized_video(
	const fs::path& input,
	const fs::path& output,
	std::uintmax_t input_size,
	const std::vector<EncodedPacket>& video_packets,
	AMediaFormat* video_format,
	const std::vector<AudioPacket>& audio_packets,
	AMediaFormat* audio_format,
	bool has_audio,
	Result& result
) {
	TemporaryFile temporary =
		create_temporary_file(output);

	MuxerGuard guard;

	guard.muxer = AMediaMuxer_new(
		temporary.fd,
		AMEDIAMUXER_OUTPUT_FORMAT_MPEG_4
	);

	if (guard.muxer == nullptr) {
		throw std::runtime_error(
			"Impossible de créer le muxeur MP4."
		);
	}

	const ssize_t video_track =
		AMediaMuxer_addTrack(
			guard.muxer,
			video_format
		);

	if (video_track < 0) {
		throw std::runtime_error(
			"Impossible d'ajouter la piste vidéo au MP4."
		);
	}

	ssize_t audio_track = -1;

	if (has_audio) {
		audio_track = AMediaMuxer_addTrack(
			guard.muxer,
			audio_format
		);

		if (audio_track < 0) {
			throw std::runtime_error(
				"Impossible d'ajouter la piste AAC au MP4."
			);
		}
	}

	require_status(
		AMediaMuxer_start(guard.muxer),
		"Impossible de démarrer le muxeur MP4."
	);

	guard.started = true;

	std::vector<MuxPacketReference> references;
	references.reserve(
		video_packets.size() + audio_packets.size()
	);

	for (size_t i = 0; i < video_packets.size(); ++i) {
		references.push_back({
			video_packets[i].presentation_time_us,
			i,
			true
		});
	}

	for (size_t i = 0; i < audio_packets.size(); ++i) {
		references.push_back({
			audio_packets[i].presentation_time_us,
			i,
			false
		});
	}

	std::stable_sort(
		references.begin(),
		references.end(),
		[](const MuxPacketReference& a,
		   const MuxPacketReference& b) {
			return a.timestamp < b.timestamp;
		}
	);

	for (const MuxPacketReference& reference : references) {
		AMediaCodecBufferInfo info{};

		const uint8_t* data = nullptr;
		ssize_t track_index = -1;

		if (reference.video) {
			const EncodedPacket& packet =
				video_packets[reference.index];

			data = packet.data.data();
			info.size = static_cast<int32_t>(packet.data.size());
			info.presentationTimeUs =
				packet.presentation_time_us;
			info.flags = packet.flags;
			track_index = video_track;
		} else {
			const AudioPacket& packet =
				audio_packets[reference.index];

			data = packet.data.data();
			info.size = static_cast<int32_t>(packet.data.size());
			info.presentationTimeUs =
				packet.presentation_time_us;
			info.flags = packet.flags;
			track_index = audio_track;
		}

		require_status(
			AMediaMuxer_writeSampleData(
				guard.muxer,
				static_cast<size_t>(track_index),
				const_cast<uint8_t*>(data),
				&info
			),
			"Impossible d'écrire un paquet dans le MP4."
		);
	}

	require_status(
		AMediaMuxer_stop(guard.muxer),
		"Impossible de finaliser le MP4."
	);

	guard.started = false;

	AMediaMuxer_delete(guard.muxer);
	guard.muxer = nullptr;

	if (fsync(temporary.fd) != 0) {
		throw std::runtime_error(
			"Impossible de synchroniser le fichier MP4 temporaire."
		);
	}

	close(temporary.fd);
	temporary.fd = -1;

	const std::uintmax_t output_size =
		fs::file_size(temporary.path);

	result.input_size = input_size;
	result.output_size = output_size;

	if (output_size >= input_size) {
		result.status = Status::OriginalKept;
		result.output_path = input;
		result.reason =
			"La vidéo optimisée n'est pas plus petite. "
			"L'original est conservé. Taille du candidat encodé : "
			+ std::to_string(output_size) + " octets.";

		result.output_size = input_size;
		return;
	}

	std::error_code rename_error;

	fs::rename(
		temporary.path,
		output,
		rename_error
	);

	if (rename_error) {
		throw std::runtime_error(
			"Impossible de déplacer le MP4 optimisé : "
			+ rename_error.message()
		);
	}

	temporary.path.clear();

	result.status = Status::Optimized;
	result.output_path = output;
	result.output_size = output_size;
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

	try {
		if (!fs::exists(input) || !fs::is_regular_file(input)) {
			throw std::runtime_error(
				"Le fichier vidéo source est introuvable."
			);
		}

		if (
			fs::absolute(input).lexically_normal()
			== fs::absolute(output).lexically_normal()
		) {
			throw std::runtime_error(
				"Les fichiers source et destination doivent être différents."
			);
		}

		if (
			config.max_fps <= 0.0
			|| !std::isfinite(config.max_fps)
			|| config.max_width <= 0
			|| config.max_height <= 0
			|| config.crf < kMinimumCrf
			|| config.crf > kMaximumCrf
		) {
			throw std::runtime_error(
				"Configuration vidéo invalide."
			);
		}

		if (output.extension() != ".mp4"
			&& output.extension() != ".MP4") {
			throw std::runtime_error(
				"La première version Android produit uniquement du MP4."
			);
		}

		const std::uintmax_t input_size =
			fs::file_size(input);

		if (!output.parent_path().empty()) {
			fs::create_directories(output.parent_path());
		}

		const int input_fd = open(
			input.c_str(),
			O_RDONLY | O_CLOEXEC
		);

		if (input_fd < 0) {
			throw std::runtime_error(
				"Impossible d'ouvrir la vidéo source."
			);
		}

		AMediaExtractor* extractor =
			AMediaExtractor_new();

		if (extractor == nullptr) {
			close(input_fd);
			throw std::runtime_error(
				"Impossible de créer le MediaExtractor."
			);
		}

		media_status_t extractor_status =
			AMediaExtractor_setDataSourceFd(
				extractor,
				input_fd,
				0,
				static_cast<off64_t>(input_size)
			);

		close(input_fd);

		require_status(
			extractor_status,
			"Impossible d'analyser le conteneur vidéo."
		);

		const int video_track =
			find_track(extractor, "video/avc");

		if (video_track < 0) {
			AMediaExtractor_delete(extractor);
			throw std::runtime_error(
				"La première version Android accepte les vidéos H.264 uniquement."
			);
		}

		AMediaFormat* video_format =
			AMediaExtractor_getTrackFormat(
				extractor,
				static_cast<size_t>(video_track)
			);

		if (video_format == nullptr) {
			AMediaExtractor_delete(extractor);
			throw std::runtime_error(
				"Impossible de lire le format de la piste vidéo."
			);
		}

		int32_t width = 0;
		int32_t height = 0;

		const bool dimensions_valid =
			AMediaFormat_getInt32(
				video_format,
				AMEDIAFORMAT_KEY_WIDTH,
				&width
			)
			&& AMediaFormat_getInt32(
				video_format,
				AMEDIAFORMAT_KEY_HEIGHT,
				&height
			)
			&& width > 0
			&& height > 0;

		if (!dimensions_valid) {
			AMediaFormat_delete(video_format);
			AMediaExtractor_delete(extractor);
			throw std::runtime_error(
				"Dimensions vidéo invalides ou indisponibles."
			);
		}

		int32_t source_fps_value = 0;
		int32_t source_bitrate_value = 0;

		AMediaFormat_getInt32(
			video_format,
			AMEDIAFORMAT_KEY_FRAME_RATE,
			&source_fps_value
		);

		AMediaFormat_getInt32(
			video_format,
			AMEDIAFORMAT_KEY_BIT_RATE,
			&source_bitrate_value
		);

		const double source_fps = source_fps_value > 0
			? static_cast<double>(source_fps_value)
			: config.max_fps;

		const double effective_fps =
			std::min(source_fps, config.max_fps);

		require_status(
			AMediaExtractor_selectTrack(
				extractor,
				static_cast<size_t>(video_track)
			),
			"Impossible de sélectionner la piste vidéo."
		);

		MediaCodecPtr decoder(
			AMediaCodec_createDecoderByType("video/avc")
		);

		if (!decoder) {
			AMediaFormat_delete(video_format);
			AMediaExtractor_delete(extractor);
			throw std::runtime_error(
				"Aucun décodeur H.264 Android disponible."
			);
		}

		const media_status_t decoder_config_status =
			AMediaCodec_configure(
				decoder.get(),
				video_format,
				nullptr,
				nullptr,
				0
			);

		AMediaFormat_delete(video_format);
		video_format = nullptr;

		if (decoder_config_status != AMEDIA_OK) {
			AMediaExtractor_delete(extractor);
			throw std::runtime_error(
				"Impossible de configurer le décodeur H.264."
			);
		}

		const double scale = std::min({
			1.0,
			static_cast<double>(config.max_width) / width,
			static_cast<double>(config.max_height) / height
		});

		const int output_width = std::max(
			2,
			static_cast<int>(std::floor(width * scale)) & ~1
		);

		const int output_height = std::max(
			2,
			static_cast<int>(std::floor(height * scale)) & ~1
		);

		int target_bitrate = calculate_video_bitrate(
			output_width,
			output_height,
			effective_fps,
			config.crf
		);

		if (source_bitrate_value > 0) {
			const int source_bitrate_cap = static_cast<int>(
				static_cast<int64_t>(source_bitrate_value) * 85 / 100
			);

			target_bitrate = std::min(
				target_bitrate,
				source_bitrate_cap
			);
		}

		AMediaFormat* encoder_format = AMediaFormat_new();

		if (encoder_format == nullptr) {
			throw std::runtime_error(
				"Impossible de créer le format de l'encodeur."
			);
		}

		AMediaFormat_setString(
			encoder_format,
			AMEDIAFORMAT_KEY_MIME,
			"video/avc"
		);

		AMediaFormat_setInt32(
			encoder_format,
			AMEDIAFORMAT_KEY_WIDTH,
			output_width
		);

		AMediaFormat_setInt32(
			encoder_format,
			AMEDIAFORMAT_KEY_HEIGHT,
			output_height
		);

		AMediaFormat_setInt32(
			encoder_format,
			AMEDIAFORMAT_KEY_BIT_RATE,
			target_bitrate
		);

		AMediaFormat_setInt32(
			encoder_format,
			AMEDIAFORMAT_KEY_FRAME_RATE,
			static_cast<int32_t>(std::ceil(effective_fps))
		);

		AMediaFormat_setInt32(
			encoder_format,
			AMEDIAFORMAT_KEY_I_FRAME_INTERVAL,
			2
		);

		AMediaFormat_setInt32(
			encoder_format,
			AMEDIAFORMAT_KEY_COLOR_FORMAT,
			21
		);

		MediaCodecPtr encoder(
			AMediaCodec_createEncoderByType("video/avc")
		);

		if (!encoder) {
			AMediaFormat_delete(encoder_format);
			throw std::runtime_error(
				"Aucun encodeur H.264 Android disponible."
			);
		}

		const media_status_t configure_status =
			AMediaCodec_configure(
				encoder.get(),
				encoder_format,
				nullptr,
				nullptr,
				AMEDIACODEC_CONFIGURE_FLAG_ENCODE
			);

		AMediaFormat_delete(encoder_format);

		if (configure_status != AMEDIA_OK) {
			encoder.reset();
			throw std::runtime_error(
				"L'encodeur H.264 refuse le format YUV420 semi-planar."
			);
		}

		const media_status_t start_status =
			AMediaCodec_start(encoder.get());

		if (start_status != AMEDIA_OK) {
			encoder.reset();
			throw std::runtime_error(
				"Impossible de démarrer l'encodeur H.264."
			);
		}

		std::vector<EncodedPacket> encoded_packets;
		MediaFormatPtr encoded_format;
		DecodedVideoFormat decoded_format;
		int64_t last_frame_timestamp = 0;

		require_status(
			AMediaCodec_start(decoder.get()),
			"Impossible de démarrer le décodeur H.264."
		);

		decode_video_track(
			extractor,
			decoder.get(),
			decoded_format,
			[&](
				DecodedFrame&& decoded_frame,
				const DecodedVideoFormat& frame_format
			) {
				last_frame_timestamp =
					decoded_frame.presentation_time_us;

				decoded_frame.data = convert_frame_to_nv12(
					decoded_frame,
					width,
					height,
					frame_format,
					output_width,
					output_height
				);

				submit_frame_to_encoder(
					encoder.get(),
					decoded_frame.data,
					decoded_frame.presentation_time_us,
					encoded_packets,
					encoded_format
				);
			}
		);

		finish_encoder(
			encoder.get(),
			encoded_packets,
			encoded_format,
			last_frame_timestamp
		);

		AMediaExtractor_delete(extractor);
		extractor = nullptr;

		std::vector<AudioPacket> audio_packets;
		MediaFormatPtr audio_format;
		const bool has_audio = extract_aac_audio(
			input,
			audio_packets,
			audio_format
		);

		mux_optimized_video(
			input,
			output,
			input_size,
			encoded_packets,
			encoded_format.get(),
			audio_packets,
			audio_format.get(),
			has_audio,
			result
		);

		return result;
	}
	catch (const std::exception& error) {
		result.status = Status::Error;
		result.error = error.what();
		return result;
	}
}

} // namespace mediaopt
