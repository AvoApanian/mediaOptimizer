
#include "mediaOptimizer/video_optimizer.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <sstream>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <system_error>

namespace fs = std::filesystem;

namespace mediaopt {
namespace {

struct VideoInfo {
	double average_fps = 0.0;
	double nominal_fps = 0.0;
	double measured_fps = 0.0;
	double duration = 0.0;
	int width = 0;
	int height = 0;
	std::string codec;
	std::uintmax_t file_size = 0;
};

std::string quote_argument(const std::string& value) {
	std::string result = "'";

	for (char c : value) {
		if (c == '\'') result += "'\\''";
		else result += c;
	}

	result += "'";
	return result;
}

std::string run_capture(const std::string& command) {
	std::string output;
	FILE* pipe = popen(command.c_str(), "r");

	if (!pipe) {
		throw std::runtime_error("Impossible de lancer FFprobe.");
	}

	char buffer[512];

	while (fgets(buffer, sizeof(buffer), pipe)) {
		output += buffer;
	}

	const int status = pclose(pipe);

	if (status != 0) {
		throw std::runtime_error("FFprobe a échoué.");
	}

	return output;
}

std::unordered_map<std::string, std::string>
parse_probe_output(const std::string& output) {
	std::unordered_map<std::string, std::string> values;
	std::istringstream stream(output);
	std::string line;

	while (std::getline(stream, line)) {
		const auto separator = line.find('=');

		if (separator != std::string::npos) {
			values[line.substr(0, separator)] =
				line.substr(separator + 1);
		}
	}

	return values;
}

double parse_fps(const std::string& value) {
	if (value.empty() || value == "N/A") return 0.0;

	try {
		const auto separator = value.find('/');

		if (separator == std::string::npos) {
			return std::stod(value);
		}

		const double numerator =
			std::stod(value.substr(0, separator));

		const double denominator =
			std::stod(value.substr(separator + 1));

		return denominator == 0.0 ? 0.0 : numerator / denominator;
	}
	catch (...) {
		return 0.0;
	}
}

double parse_double(const std::string& value) {
	try {
		return std::stod(value);
	}
	catch (...) {
		return 0.0;
	}
}

int parse_int(const std::string& value) {
	try {
		return std::stoi(value);
	}
	catch (...) {
		return 0;
	}
}

VideoInfo analyze_video(const fs::path& input) {
	const std::string command =
		"ffprobe -v error -count_frames -select_streams v:0 "
		"-show_entries stream=codec_name,width,height,avg_frame_rate,r_frame_rate,nb_read_frames "
		"-show_entries format=duration "
		"-of default=noprint_wrappers=1 " +
		quote_argument(input.string());

	const auto values = parse_probe_output(run_capture(command));

	VideoInfo info;

	auto get = [&values](const std::string& key) -> std::string {
		const auto it = values.find(key);
		return it == values.end() ? "" : it->second;
	};

	info.average_fps = parse_fps(get("avg_frame_rate"));
	info.nominal_fps = parse_fps(get("r_frame_rate"));
	info.width = parse_int(get("width"));
	info.height = parse_int(get("height"));
	info.duration = parse_double(get("duration"));
	const double frame_count = parse_double(get("nb_read_frames"));

	if (frame_count > 0.0 && info.duration > 0.0) {
		info.measured_fps = frame_count / info.duration;
	}
	info.codec = get("codec_name");

	std::error_code ec;
	info.file_size = fs::file_size(input, ec);

	if (ec) {
		throw std::runtime_error(
			"Impossible de lire la taille du fichier."
		);
	}

	if (info.width <= 0 || info.height <= 0) {
		throw std::runtime_error(
			"Dimensions vidéo invalides."
		);
	}

	return info;
}

std::string normalized_extension(const fs::path& path) {
	std::string extension = path.extension().string();

	std::transform(
		extension.begin(),
		extension.end(),
		extension.begin(),
		[](unsigned char c) {
			return static_cast<char>(std::tolower(c));
		}
	);

	return extension;
}

fs::path make_temporary_path(const fs::path& output) {
	const fs::path parent = output.parent_path().empty()
		? fs::current_path()
		: output.parent_path();

	const std::string filename =
		output.stem().string() +
		".mediaopt-tmp" +
		output.extension().string();

	return parent / filename;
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

	fs::path temporary_output;

	try {
		if (!fs::exists(input) || !fs::is_regular_file(input)) {
			throw std::runtime_error(
				"Fichier vidéo introuvable ou invalide."
			);
		}

		if (fs::absolute(input).lexically_normal() ==
			fs::absolute(output).lexically_normal()) {
			throw std::runtime_error(
				"Le fichier de sortie doit être différent de l'original."
			);
		}

		if (
			config.max_fps <= 0.0 ||
			config.max_width <= 0 ||
			config.max_height <= 0 ||
			config.crf < 0 ||
			config.crf > 51
		) {
			throw std::runtime_error(
				"Configuration vidéo invalide."
			);
		}

		const VideoInfo info = analyze_video(input);

		const double fps = info.measured_fps > 0.0
			? info.measured_fps
			: (info.average_fps > 0.0
				? info.average_fps
				: info.nominal_fps);

		if (fps <= 0.0) {
			throw std::runtime_error(
				"Impossible de déterminer les FPS."
			);
		}

		const bool reduce_fps =
			fps > config.max_fps + 0.01;

		if (!output.parent_path().empty()) {
			fs::create_directories(output.parent_path());
		}

		std::string filter;

		filter =
			"scale=w=min(iw\\," +
			std::to_string(config.max_width) +
			"):h=min(ih\\," +
			std::to_string(config.max_height) +
			"):force_original_aspect_ratio=decrease"
			":force_divisible_by=2";

		if (reduce_fps) {
			filter += ",fps=" + std::to_string(config.max_fps);
		}

		temporary_output = make_temporary_path(output);

		std::error_code ec;
		fs::remove(temporary_output, ec);

		std::string command =
			"ffmpeg -hide_banner -y "
			"-i " + quote_argument(input.string()) +
			" -map 0:v:0 -map 0:a? "
			"-vf " + quote_argument(filter) +
			" -c:v libx264 "
			"-crf " + std::to_string(config.crf) +
			" -preset medium "
			"-c:a copy ";

		command += "-fps_mode:v vfr ";

		command += quote_argument(temporary_output.string());

		const int status = std::system(command.c_str());

		if (status != 0 || !fs::exists(temporary_output)) {
			throw std::runtime_error(
				"L'encodage FFmpeg a échoué."
			);
		}

		const VideoInfo output_info = analyze_video(temporary_output);

		if (output_info.duration <= 0.0) {
			throw std::runtime_error(
				"La vidéo encodée possède une durée invalide."
			);
		}

		const std::uintmax_t temporary_size =
			output_info.file_size;

		result.input_size = info.file_size;

		if (temporary_size < result.input_size) {
			fs::rename(temporary_output, output);

			result.output_size = fs::file_size(output);
			result.status = Status::Optimized;
			result.reason = "Vidéo optimisée.";
		}
		else {
			if (normalized_extension(input) !=
				normalized_extension(output)) {
				throw std::runtime_error(
					"La conversion produit un fichier plus volumineux "
					"que l'original. L'original ne peut pas être conservé "
					"sous une extension différente."
				);
			}

			fs::remove(temporary_output);

			fs::copy_file(
				input,
				output,
				fs::copy_options::overwrite_existing
			);

			result.output_size = fs::file_size(output);
			result.status = Status::OriginalKept;
			result.reason =
				"Optimisation inutile : original conservé.";
		}

		return result;
	}
	catch (const std::exception& error) {
		if (!temporary_output.empty()) {
			std::error_code ec;
			fs::remove(temporary_output, ec);
		}

		result.status = Status::Error;
		result.error = error.what();
		return result;
	}
}

} // namespace mediaopt
