#define _XOPEN_SOURCE 700
#define _POSIX_C_SOURCE 200809L

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <glob.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <syslog.h>
#include <time.h>
#include <unistd.h>

#define PROGRAM_NAME "fancontrol"
#define PROGRAM_VERSION "2.3.0"
#define AUTO_VALUE "auto"
#define DEFAULT_SYSFS_ROOT "/sys"
#define DEFAULT_STATUS_FILE "/var/run/fancontrol.status"
#define DEFAULT_MODEM_HELPER "/usr/libexec/fancontrol-modem-temp"
#define MAX_HWMON_CHANNELS 32
#define MAX_TEMP_SOURCES 16
#define MAX_SOURCE_ID 96
#define MAX_WIFI_SOURCES 8
#define MODEM_REFRESH_MS 10000
#define MODEM_STALE_MS 35000
#define HELPER_TIMEOUT_MS 2000
#define THERMAL_TEMP_INVALID (-274000)

enum source_kind {
	SOURCE_CPU,
	SOURCE_WIFI,
	SOURCE_MODEM,
	SOURCE_UNKNOWN,
};

struct source_spec {
	char id[MAX_SOURCE_ID];
};

struct fan_config {
	char thermal_file[PATH_MAX];
	char thermal_zone[128];
	char fan_file[PATH_MAX];
	char fan_hwmon[128];
	char enable_file[PATH_MAX];
	char cooling_device[PATH_MAX];
	struct source_spec sources[MAX_TEMP_SOURCES];
	size_t source_count;
	int start_temp;
	int full_speed_temp;
	int hysteresis;
	int start_pwm;
	int max_pwm;
	int kick_pwm;
	int kick_ms;
	int fail_safe_pwm;
	int exit_pwm;
	int temp_div;
	int interval;
	bool debug;
	bool once;
	bool probe;
};

struct temp_source {
	char id[MAX_SOURCE_ID];
	enum source_kind kind;
	char kind_name[8];
	char name[128];
	char detail[PATH_MAX];
	char path[PATH_MAX];
	char section[64];
	char error[160];
	int div;
	bool selected;
	bool available;
	bool has_last;
	int64_t temp_mc;
	int64_t last_attempt_ms;
	int64_t last_ok_ms;
};

struct kernel_trip {
	char path[PATH_MAX];
	int temperature;
};

struct fan_runtime {
	char thermal_file[PATH_MAX];
	char fan_file[PATH_MAX];
	char enable_file[PATH_MAX];
	char rpm_file[PATH_MAX];
	char kernel_state_file[PATH_MAX];
	struct kernel_trip *kernel_trips;
	struct temp_source sources[MAX_TEMP_SOURCES];
	size_t source_count;
	size_t kernel_trip_count;
	int kernel_lock_fd;
	bool kernel_state_saved;
	bool fan_active;
};

static const char *sysfs_root = DEFAULT_SYSFS_ROOT;
static const char *status_file = DEFAULT_STATUS_FILE;
static char status_json_file[PATH_MAX];
static const char *modem_helper = DEFAULT_MODEM_HELPER;
static volatile sig_atomic_t stop_requested;

static void usage(FILE *stream, const char *name)
{
	fprintf(stream,
		"Usage: %s [options]\n"
		"  -T path       temperature sysfs path or 'auto'\n"
		"  -Z type       preferred thermal zone type or 'auto'\n"
		"  -S source     temperature source (cpu, wifi:<id>, modem:<section>); repeatable\n"
		"  -F path       PWM sysfs path or 'auto'\n"
		"  -N name       preferred hwmon name or 'auto'\n"
		"  -E path       pwm enable sysfs path or 'auto'\n"
		"  -C path       kernel cooling device, 'auto' or 'none'\n"
		"  -t degrees    fan start temperature\n"
		"  -x degrees    full-speed temperature\n"
		"  -H degrees    stop hysteresis\n"
		"  -s pwm        minimum running PWM (1-255)\n"
		"  -m pwm        maximum PWM (1-255)\n"
		"  -k pwm        start kick PWM, 0 disables the kick\n"
		"  -K ms         start kick duration in milliseconds\n"
		"  -f pwm        PWM used after a sensor failure\n"
		"  -q pwm        PWM used when the daemon exits\n"
		"  -d divisor    temperature input divisor\n"
		"  -i seconds    polling interval\n"
		"  -D            enable debug logging\n"
		"  -1            run one control cycle and exit\n"
		"  -p            print discovered temperature sources as JSON and exit\n"
		"  -v            print version\n"
		"  -h            show this help\n",
		name);
}

static int copy_string(char *dest, size_t size, const char *source)
{
	int len;

	if (!source || strpbrk(source, "\r\n"))
		return -1;

	len = snprintf(dest, size, "%s", source);
	return len < 0 || (size_t)len >= size ? -1 : 0;
}

static bool is_auto(const char *value)
{
	return !value[0] || strcmp(value, AUTO_VALUE) == 0;
}

static int parse_int(const char *text, int min, int max, const char *name)
{
	char *end = NULL;
	long value;

	errno = 0;
	value = strtol(text, &end, 10);
	if (errno || !end || *end || value < min || value > max) {
		fprintf(stderr, "Invalid %s: %s\n", name, text);
		exit(EXIT_FAILURE);
	}

	return (int)value;
}

static int read_text_file(const char *path, char *buffer, size_t size)
{
	ssize_t length;
	int fd;

	if (!size)
		return -1;

	fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return -1;

	length = read(fd, buffer, size - 1);
	close(fd);
	if (length <= 0)
		return -1;

	buffer[length] = '\0';
	buffer[strcspn(buffer, "\r\n")] = '\0';
	return 0;
}

static int read_long_file(const char *path, long *value)
{
	char buffer[64];
	char *end = NULL;
	long parsed;

	if (read_text_file(path, buffer, sizeof(buffer)))
		return -1;

	errno = 0;
	parsed = strtol(buffer, &end, 10);
	if (errno || end == buffer)
		return -1;

	while (*end == ' ' || *end == '\t')
		end++;
	if (*end)
		return -1;

	*value = parsed;
	return 0;
}

static int write_long_file(const char *path, int value)
{
	char buffer[32];
	ssize_t written;
	int length;
	int fd;

	length = snprintf(buffer, sizeof(buffer), "%d\n", value);
	if (length < 0 || (size_t)length >= sizeof(buffer))
		return -1;

	fd = open(path, O_WRONLY | O_TRUNC | O_CLOEXEC);
	if (fd < 0)
		return -1;

	written = write(fd, buffer, (size_t)length);
	if (close(fd) || written != length)
		return -1;

	return 0;
}

static void sleep_ms(unsigned int milliseconds)
{
	struct timespec remaining = {
		.tv_sec = milliseconds / 1000,
		.tv_nsec = (long)(milliseconds % 1000) * 1000000L,
	};

	while (!stop_requested && nanosleep(&remaining, &remaining) && errno == EINTR)
		;
}

static int preferred_thermal_score(const char *type)
{
	static const char * const preferred[] = {
		"cpu-top-thermal", "cpu_top_thermal", "cpu-thermal",
		"cpu_thermal", "soc-thermal", "soc_thermal",
	};
	size_t i;

	for (i = 0; i < sizeof(preferred) / sizeof(preferred[0]); i++)
		if (strcmp(type, preferred[i]) == 0)
			return (int)i;

	return 100;
}

static int preferred_hwmon_temp_score(const char *name)
{
	if (strstr(name, "cpu") || strstr(name, "CPU"))
		return 0;
	if (strstr(name, "soc") || strstr(name, "SoC"))
		return 1;

	return 100;
}

static int discover_hwmon_temperature(char *result, size_t result_size)
{
	char pattern[PATH_MAX];
	char name_file[PATH_MAX];
	char hwmon_name[128];
	char candidate[PATH_MAX];
	char best[PATH_MAX] = "";
	glob_t paths = { 0 };
	int best_score = INT_MAX;
	size_t i;

	if (snprintf(pattern, sizeof(pattern), "%s/class/hwmon/hwmon*", sysfs_root) >=
	    (int)sizeof(pattern))
		return -1;
	if (glob(pattern, 0, NULL, &paths))
		return -1;

	for (i = 0; i < paths.gl_pathc; i++) {
		int channel;
		int score;

		if (snprintf(name_file, sizeof(name_file), "%s/name", paths.gl_pathv[i]) >=
		    (int)sizeof(name_file) ||
		    read_text_file(name_file, hwmon_name, sizeof(hwmon_name)))
			hwmon_name[0] = '\0';
		score = preferred_hwmon_temp_score(hwmon_name);

		for (channel = 1; channel <= MAX_HWMON_CHANNELS; channel++) {
			if (snprintf(candidate, sizeof(candidate), "%s/temp%d_input",
				     paths.gl_pathv[i], channel) >= (int)sizeof(candidate))
				continue;
			if (access(candidate, R_OK))
				continue;
			if (score < best_score) {
				copy_string(best, sizeof(best), candidate);
				best_score = score;
			}
			break;
		}
	}

	globfree(&paths);
	if (!best[0])
		return -1;

	return copy_string(result, result_size, best);
}

static int discover_thermal_file(const struct fan_config *config,
				 char *result, size_t result_size)
{
	char pattern[PATH_MAX];
	char type_file[PATH_MAX];
	char type[128];
	char best[PATH_MAX] = "";
	glob_t paths = { 0 };
	int best_score = INT_MAX;
	size_t i;

	if (snprintf(pattern, sizeof(pattern), "%s/class/thermal/thermal_zone*/temp",
		     sysfs_root) >= (int)sizeof(pattern))
		return -1;

	if (glob(pattern, 0, NULL, &paths)) {
		if (is_auto(config->thermal_zone))
			return discover_hwmon_temperature(result, result_size);
		return -1;
	}

	for (i = 0; i < paths.gl_pathc; i++) {
		char *slash;
		int score;

		if (access(paths.gl_pathv[i], R_OK))
			continue;

		if (copy_string(type_file, sizeof(type_file), paths.gl_pathv[i]))
			continue;
		slash = strrchr(type_file, '/');
		if (!slash)
			continue;
		copy_string(slash + 1, sizeof(type_file) - (size_t)(slash + 1 - type_file),
			    "type");
		if (read_text_file(type_file, type, sizeof(type)))
			type[0] = '\0';

		if (!is_auto(config->thermal_zone)) {
			if (strcmp(config->thermal_zone, type) != 0)
				continue;
			score = 0;
		} else {
			score = preferred_thermal_score(type);
		}

		if (score < best_score) {
			copy_string(best, sizeof(best), paths.gl_pathv[i]);
			best_score = score;
		}
	}

	globfree(&paths);
	if (!best[0]) {
		if (is_auto(config->thermal_zone))
			return discover_hwmon_temperature(result, result_size);
		return -1;
	}

	return copy_string(result, result_size, best);
}

static bool valid_pwm_basename(const char *name, int *channel)
{
	char trailing;
	int parsed;

	if (sscanf(name, "pwm%d%c", &parsed, &trailing) != 1 ||
	    parsed < 1 || parsed > MAX_HWMON_CHANNELS)
		return false;

	*channel = parsed;
	return true;
}

static int derive_fan_paths(const char *pwm_file, struct fan_runtime *runtime)
{
	char directory[PATH_MAX];
	const char *basename;
	char *slash;
	int channel;
	int length;

	if (copy_string(directory, sizeof(directory), pwm_file))
		return -1;
	slash = strrchr(directory, '/');
	if (!slash)
		return -1;
	basename = slash + 1;
	if (!valid_pwm_basename(basename, &channel))
		return 0;
	*slash = '\0';

	if (is_auto(runtime->enable_file)) {
		length = snprintf(runtime->enable_file, sizeof(runtime->enable_file),
				  "%s/pwm%d_enable", directory, channel);
		if (length < 0 || (size_t)length >= sizeof(runtime->enable_file))
			return -1;
		if (access(runtime->enable_file, W_OK))
			runtime->enable_file[0] = '\0';
	}

	length = snprintf(runtime->rpm_file, sizeof(runtime->rpm_file),
			  "%s/fan%d_input", directory, channel);
	if (length < 0 || (size_t)length >= sizeof(runtime->rpm_file))
		return -1;
	if (access(runtime->rpm_file, R_OK))
		runtime->rpm_file[0] = '\0';

	return 0;
}

static int discover_fan_file(const struct fan_config *config,
			     struct fan_runtime *runtime)
{
	char pattern[PATH_MAX];
	char name_file[PATH_MAX];
	char hwmon_name[128];
	char candidate[PATH_MAX];
	char best[PATH_MAX] = "";
	glob_t paths = { 0 };
	int best_score = INT_MAX;
	size_t i;

	if (snprintf(pattern, sizeof(pattern), "%s/class/hwmon/hwmon*", sysfs_root) >=
	    (int)sizeof(pattern))
		return -1;
	if (glob(pattern, 0, NULL, &paths))
		return -1;

	for (i = 0; i < paths.gl_pathc; i++) {
		int channel;
		int score;

		snprintf(name_file, sizeof(name_file), "%s/name", paths.gl_pathv[i]);
		if (read_text_file(name_file, hwmon_name, sizeof(hwmon_name)))
			continue;

		if (!is_auto(config->fan_hwmon)) {
			if (strcmp(config->fan_hwmon, hwmon_name) != 0)
				continue;
			score = 0;
		} else {
			score = strcmp(hwmon_name, "pwmfan") == 0 ? 0 : 100;
		}

		for (channel = 1; channel <= MAX_HWMON_CHANNELS; channel++) {
			snprintf(candidate, sizeof(candidate), "%s/pwm%d",
				 paths.gl_pathv[i], channel);
			if (access(candidate, R_OK | W_OK))
				continue;
			if (score < best_score) {
				copy_string(best, sizeof(best), candidate);
				best_score = score;
			}
			break;
		}
	}

	globfree(&paths);
	if (!best[0])
		return -1;
	if (copy_string(runtime->fan_file, sizeof(runtime->fan_file), best))
		return -1;

	return derive_fan_paths(runtime->fan_file, runtime);
}

static const char *kind_name(enum source_kind kind)
{
	switch (kind) {
	case SOURCE_CPU:
		return "cpu";
	case SOURCE_WIFI:
		return "wifi";
	case SOURCE_MODEM:
		return "modem";
	default:
		return "unknown";
	}
}

static bool valid_source_section(const char *section)
{
	const unsigned char *p = (const unsigned char *)section;
	size_t length = section ? strlen(section) : 0;

	if (!length || length > 32)
		return false;
	while (*p) {
		if (!isalnum(*p) && *p != '_')
			return false;
		p++;
	}
	return true;
}

static bool valid_source_id(const char *id)
{
	const char *suffix;

	if (!id || !*id || strlen(id) >= MAX_SOURCE_ID)
		return false;
	if (strcmp(id, "cpu") == 0)
		return true;
	if (strncmp(id, "modem:", 6) == 0)
		return valid_source_section(id + 6);
	if (strncmp(id, "wifi:", 5) == 0) {
		size_t length = 0;

		suffix = id + 5;
		while (suffix[length]) {
			unsigned char c = (unsigned char)suffix[length];

			if (!isalnum(c) && c != '_' && c != '.' && c != '-' && c != ':' && c != '#')
				return false;
			length++;
		}
		return length > 0 && length <= 80;
	}
	return false;
}

static bool contains_ci(const char *haystack, const char *needle)
{
	size_t needle_length;
	size_t i;

	if (!haystack || !needle || !*needle)
		return false;
	needle_length = strlen(needle);
	for (; *haystack; haystack++) {
		for (i = 0; i < needle_length; i++)
			if (tolower((unsigned char)haystack[i]) != tolower((unsigned char)needle[i]))
				break;
		if (i == needle_length)
			return true;
	}
	return false;
}

static int64_t monotonic_ms(void)
{
	struct timespec ts;

	if (clock_gettime(CLOCK_MONOTONIC, &ts))
		return 0;
	return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void json_write_string(FILE *stream, const char *value)
{
	const unsigned char *p = (const unsigned char *)(value ? value : "");

	fputc('"', stream);
	while (*p) {
		switch (*p) {
		case '"':
			fputs("\\\"", stream);
			break;
		case '\\':
			fputs("\\\\", stream);
			break;
		case '\b':
			fputs("\\b", stream);
			break;
		case '\f':
			fputs("\\f", stream);
			break;
		case '\n':
			fputs("\\n", stream);
			break;
		case '\r':
			fputs("\\r", stream);
			break;
		case '\t':
			fputs("\\t", stream);
			break;
		default:
			if (*p < 0x20)
				fprintf(stream, "\\u%04x", *p);
			else
				fputc(*p, stream);
			break;
		}
		p++;
	}
	fputc('"', stream);
}

static void json_write_bool(FILE *stream, bool value)
{
	fputs(value ? "true" : "false", stream);
}

static void json_write_temp(FILE *stream, bool valid, int64_t temp_mc)
{
	long long value = (long long)temp_mc;

	if (!valid) {
		fputs("null", stream);
		return;
	}
	if (value < 0) {
		fputc('-', stream);
		value = -value;
	}
	fprintf(stream, "%lld.%03lld", value / 1000, value % 1000);
}

static void json_write_pwm_pct(FILE *stream, int pwm)
{
	int tenths;

	pwm = pwm < 0 ? 0 : (pwm > 255 ? 255 : pwm);
	tenths = (pwm * 1000 + 127) / 255;
	fprintf(stream, "%d.%d", tenths / 10, tenths % 10);
}

static int wait_child(pid_t pid, int *status)
{
	while (waitpid(pid, status, 0) < 0) {
		if (errno != EINTR)
			return -1;
	}
	return 0;
}

/* Run the qmodem helper without a shell. section == NULL lists modem sections. */
static int run_modem_helper(const char *section, char *output, size_t output_size)
{
	char *const list_argv[] = {
		(char *)modem_helper, (char *)"--list", NULL,
	};
	char *const temp_argv[] = {
		(char *)modem_helper, (char *)section, NULL,
	};
	char *const *argv = section ? temp_argv : list_argv;
	int pipefd[2];
	int status = 0;
	size_t used = 0;
	bool eof = false;
	bool failed = false;
	int64_t deadline;
	pid_t pid;

	if (!output_size)
		return -1;
	output[0] = '\0';
	if (pipe(pipefd))
		return -1;
	pid = fork();
	if (pid < 0) {
		close(pipefd[0]);
		close(pipefd[1]);
		return -1;
	}
	if (pid == 0) {
		int devnull;

		setpgid(0, 0);
		close(pipefd[0]);
		dup2(pipefd[1], STDOUT_FILENO);
		devnull = open("/dev/null", O_WRONLY);
		if (devnull >= 0) {
			dup2(devnull, STDERR_FILENO);
			close(devnull);
		}
		close(pipefd[1]);
		execv(modem_helper, argv);
		_exit(127);
	}

	close(pipefd[1]);
	if (fcntl(pipefd[0], F_SETFL, O_NONBLOCK))
		failed = true;
	deadline = monotonic_ms() + HELPER_TIMEOUT_MS;
	while (!failed && !eof) {
		struct pollfd pfd = {
			.fd = pipefd[0],
			.events = POLLIN | POLLHUP,
		};
		int64_t remaining = deadline - monotonic_ms();
		int ready;

		if (remaining <= 0)
			break;
		ready = poll(&pfd, 1, (int)remaining);
		if (ready < 0) {
			if (errno == EINTR)
				continue;
			failed = true;
			break;
		}
		if (!ready)
			break;

		for (;;) {
			char chunk[256];
			ssize_t length = read(pipefd[0], chunk, sizeof(chunk));

			if (length > 0) {
				size_t copy = (size_t)length;

				if (used + copy >= output_size)
					copy = output_size - 1 - used;
				if (copy) {
					memcpy(output + used, chunk, copy);
					used += copy;
				}
				continue;
			}
			if (!length) {
				eof = true;
				break;
			}
			if (errno == EINTR)
				continue;
			if (errno == EAGAIN || errno == EWOULDBLOCK)
				break;
			failed = true;
			break;
		}
	}
	if (!eof) {
		kill(-pid, SIGKILL);
		kill(pid, SIGKILL);
		failed = true;
	}
	close(pipefd[0]);
	if (wait_child(pid, &status))
		failed = true;
	if (failed || !WIFEXITED(status) || WEXITSTATUS(status) != 0 || !used)
		return -1;

	while (used && isspace((unsigned char)output[used - 1]))
		used--;
	output[used] = '\0';
	return used ? 0 : -1;
}

static int parse_modem_temperature(const char *text, int64_t *temp_mc)
{
	char *end = NULL;
	double value;

	errno = 0;
	value = strtod(text, &end);
	if (errno || end == text)
		return -1;
	while (*end && isspace((unsigned char)*end))
		end++;
	if (*end || !(value > 0.0 && value < 200.0))
		return -1;
	*temp_mc = (int64_t)(value * 1000.0 + 0.5);
	return 0;
}

static struct temp_source *find_source(struct fan_runtime *runtime, const char *id)
{
	size_t i;

	for (i = 0; i < runtime->source_count; i++)
		if (strcmp(runtime->sources[i].id, id) == 0)
			return &runtime->sources[i];
	return NULL;
}

static struct temp_source *add_source(struct fan_runtime *runtime, const char *id,
				      enum source_kind kind, const char *name,
				      const char *detail)
{
	struct temp_source *source;

	if (runtime->source_count >= MAX_TEMP_SOURCES || find_source(runtime, id))
		return NULL;
	source = &runtime->sources[runtime->source_count++];
	memset(source, 0, sizeof(*source));
	snprintf(source->id, sizeof(source->id), "%s", id);
	source->kind = kind;
	snprintf(source->kind_name, sizeof(source->kind_name), "%s", kind_name(kind));
	snprintf(source->name, sizeof(source->name), "%s", name ? name : id);
	snprintf(source->detail, sizeof(source->detail), "%s", detail ? detail : "");
	return source;
}

static bool configured_source(const struct fan_config *config, const char *id)
{
	size_t i;

	if (!config->source_count)
		return strcmp(id, "cpu") == 0;
	for (i = 0; i < config->source_count; i++)
		if (strcmp(config->sources[i].id, id) == 0)
			return true;
	return false;
}

static bool is_wifi_hwmon(const char *name, const char *directory)
{
	static const char * const prefixes[] = {
		"mt7915", "mt7921", "mt7925", "mt7996", "ath10k", "ath11k",
		"ath12k", "rtw88", "rtw89", "iwlwifi", "brcmfmac",
	};
	char path[PATH_MAX];
	char resolved[PATH_MAX];
	size_t i;

	for (i = 0; i < sizeof(prefixes) / sizeof(prefixes[0]); i++)
		if (contains_ci(name, prefixes[i]))
			return true;

	if (snprintf(path, sizeof(path), "%s/device", directory) < (int)sizeof(path) &&
	    realpath(path, resolved)) {
		if (strstr(resolved, "/ieee80211/") || strstr(resolved, "/net/wireless/"))
			return true;
	}
	if (realpath(directory, resolved) &&
	    (strstr(resolved, "/ieee80211/") || strstr(resolved, "/net/wireless/")))
		return true;
	return false;
}

struct wifi_candidate {
	char name[128];
	char key_name[128];
	char path[PATH_MAX];
	char fingerprint[PATH_MAX];
	char key[MAX_SOURCE_ID];
};

static int wifi_candidate_cmp(const void *a, const void *b)
{
	const struct wifi_candidate *left = a;
	const struct wifi_candidate *right = b;
	int result = strcmp(left->key_name, right->key_name);

	return result ? result : strcmp(left->fingerprint, right->fingerprint);
}

static int read_hex_file(const char *path, unsigned long *value)
{
	char buffer[32];
	char *end = NULL;
	unsigned long parsed;

	if (read_text_file(path, buffer, sizeof(buffer)))
		return -1;
	errno = 0;
	parsed = strtoul(buffer, &end, 0);
	if (errno || end == buffer || *end)
		return -1;
	*value = parsed;
	return 0;
}

/* The mt7915e driver serves both MT7915 and MT7916 and always names its
 * hwmon devices "mt7915_phyN". Resolve the actual chip from the PCI ID for
 * the display name only; the source key stays tied to the hwmon name so
 * saved temp_sources selections remain valid across this mapping. */
static void wifi_display_name(const char *hwmon_dir, const char *hwmon_name,
			      char *display, size_t display_size)
{
	char path[PATH_MAX];
	const char *label = NULL;
	const char *suffix;
	unsigned long vendor = 0;
	unsigned long device = 0;

	snprintf(display, display_size, "%s", hwmon_name);
	if (snprintf(path, sizeof(path), "%s/device/device/vendor", hwmon_dir) >=
		    (int)sizeof(path) ||
	    read_hex_file(path, &vendor) || vendor != 0x14c3)
		return;
	if (snprintf(path, sizeof(path), "%s/device/device/device", hwmon_dir) >=
		    (int)sizeof(path) ||
	    read_hex_file(path, &device))
		return;
	if (device == 0x7906)
		label = "MT7916";
	else if (device == 0x7915)
		label = "MT7915";
	else
		return;
	suffix = strchr(hwmon_name, '_');
	suffix = suffix && suffix[1] ? suffix + 1 : hwmon_name;
	snprintf(display, display_size, "%s · %s", label, suffix);
}

static void discover_wifi_sources(struct fan_runtime *runtime)
{
	struct wifi_candidate candidates[MAX_WIFI_SOURCES];
	char pattern[PATH_MAX];
	glob_t paths = { 0 };
	size_t count = 0;
	size_t i;

	if (snprintf(pattern, sizeof(pattern), "%s/class/hwmon/hwmon*", sysfs_root) >=
	    (int)sizeof(pattern) ||
	    glob(pattern, 0, NULL, &paths))
		return;

	for (i = 0; i < paths.gl_pathc && count < MAX_WIFI_SOURCES; i++) {
		char name_file[PATH_MAX];
		char device_file[PATH_MAX];
		char hwmon_name[128] = "";
		char temp_path[PATH_MAX] = "";
		char resolved[PATH_MAX] = "";
		int channel;

		if (snprintf(name_file, sizeof(name_file), "%s/name", paths.gl_pathv[i]) >=
		    (int)sizeof(name_file) ||
		    read_text_file(name_file, hwmon_name, sizeof(hwmon_name)) ||
		    !is_wifi_hwmon(hwmon_name, paths.gl_pathv[i]))
			continue;
		for (channel = 1; channel <= MAX_HWMON_CHANNELS; channel++) {
			if (snprintf(temp_path, sizeof(temp_path), "%s/temp%d_input",
				     paths.gl_pathv[i], channel) >= (int)sizeof(temp_path))
				continue;
			if (!access(temp_path, R_OK))
				break;
		}
		if (channel > MAX_HWMON_CHANNELS)
			continue;
		if (snprintf(device_file, sizeof(device_file), "%s/device", paths.gl_pathv[i]) <
		    (int)sizeof(device_file) && !realpath(device_file, resolved))
			resolved[0] = '\0';
		if (!resolved[0])
			snprintf(resolved, sizeof(resolved), "%s", paths.gl_pathv[i]);
		snprintf(candidates[count].key_name, sizeof(candidates[count].key_name),
			 "%s", hwmon_name);
		wifi_display_name(paths.gl_pathv[i], hwmon_name,
				  candidates[count].name, sizeof(candidates[count].name));
		snprintf(candidates[count].path, sizeof(candidates[count].path), "%s", temp_path);
		snprintf(candidates[count].fingerprint, sizeof(candidates[count].fingerprint),
			 "%s", resolved);
		count++;
	}
	globfree(&paths);
	if (!count)
		return;

	qsort(candidates, count, sizeof(candidates[0]), wifi_candidate_cmp);
	for (i = 0; i < count; i++) {
		size_t j, total = 0, occurrence = 0;
		struct temp_source *source;

		for (j = 0; j < count; j++)
			if (strcmp(candidates[j].key_name, candidates[i].key_name) == 0)
				total++;
		for (j = 0; j <= i; j++)
			if (strcmp(candidates[j].key_name, candidates[i].key_name) == 0)
				occurrence++;
		if (total > 1)
			snprintf(candidates[i].key, sizeof(candidates[i].key), "wifi:%s#%zu",
				 candidates[i].key_name, occurrence);
		else
			snprintf(candidates[i].key, sizeof(candidates[i].key), "wifi:%s",
				 candidates[i].key_name);
		if (!valid_source_id(candidates[i].key))
			continue;
		source = add_source(runtime, candidates[i].key, SOURCE_WIFI,
				    candidates[i].name, candidates[i].path);
		if (!source)
			break;
		snprintf(source->path, sizeof(source->path), "%s", candidates[i].path);
		source->div = 1000;
	}
}

static void discover_modem_sources(struct fan_runtime *runtime)
{
	char output[2048];
	char *line, *save = NULL;

	if (run_modem_helper(NULL, output, sizeof(output)))
		return;
	for (line = strtok_r(output, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
		char id[MAX_SOURCE_ID];
		char detail[96];
		struct temp_source *source;

		while (*line && isspace((unsigned char)*line))
			line++;
		{
			size_t length = strlen(line);

			while (length && isspace((unsigned char)line[length - 1]))
				line[--length] = '\0';
		}
		if (!valid_source_section(line))
			continue;
		snprintf(id, sizeof(id), "modem:%s", line);
		snprintf(detail, sizeof(detail), "qmodem · %s", line);
		source = add_source(runtime, id, SOURCE_MODEM, line, detail);
		if (source)
			snprintf(source->section, sizeof(source->section), "%s", line);
	}
}

static int build_sources(const struct fan_config *config, struct fan_runtime *runtime)
{
	struct temp_source *source;
	size_t i;

	runtime->source_count = 0;

	source = add_source(runtime, "cpu", SOURCE_CPU, "CPU / SoC",
			    runtime->thermal_file[0] ? runtime->thermal_file : "auto");
	if (source) {
		source->div = config->temp_div > 0 ? config->temp_div : 1000;
		if (runtime->thermal_file[0]) {
			snprintf(source->path, sizeof(source->path), "%s", runtime->thermal_file);
		} else {
			snprintf(source->error, sizeof(source->error),
				 "no readable thermal sensor was found");
		}
	}

	discover_wifi_sources(runtime);
	discover_modem_sources(runtime);

	for (i = 0; i < config->source_count; i++) {
		const char *id = config->sources[i].id;

		if (find_source(runtime, id))
			continue;
		if (strncmp(id, "wifi:", 5) == 0) {
			source = add_source(runtime, id, SOURCE_WIFI, id + 5, "not detected");
			if (source)
				snprintf(source->error, sizeof(source->error), "source not found");
		} else if (strncmp(id, "modem:", 6) == 0) {
			char detail[96];

			snprintf(detail, sizeof(detail), "qmodem · %s", id + 6);
			source = add_source(runtime, id, SOURCE_MODEM, id + 6, detail);
			if (source) {
				snprintf(source->section, sizeof(source->section), "%s", id + 6);
				snprintf(source->error, sizeof(source->error), "source not found");
			}
		}
	}

	for (i = 0; i < runtime->source_count; i++) {
		runtime->sources[i].selected =
			configured_source(config, runtime->sources[i].id);
	}
	return 0;
}

static void refresh_source(struct fan_runtime *runtime, struct temp_source *source,
			   int64_t now, bool force)
{
	(void)runtime;
	if (source->kind == SOURCE_CPU || source->kind == SOURCE_WIFI) {
		long raw;

		if (source->path[0] && !read_long_file(source->path, &raw)) {
			source->temp_mc = (int64_t)raw * 1000 / (source->div > 0 ? source->div : 1000);
			source->available = true;
			source->error[0] = '\0';
		} else {
			source->available = false;
			if (!source->error[0])
				snprintf(source->error, sizeof(source->error), "temperature read failed");
		}
		return;
	}

	if (source->kind != SOURCE_MODEM)
		return;
	if (!force && source->last_attempt_ms &&
	    now - source->last_attempt_ms < MODEM_REFRESH_MS)
		return;
	source->last_attempt_ms = now;

	{
		char output[64];
		int64_t temp_mc;

		if (source->section[0] &&
		    !run_modem_helper(source->section, output, sizeof(output)) &&
		    !parse_modem_temperature(output, &temp_mc)) {
			source->temp_mc = temp_mc;
			source->available = true;
			source->has_last = true;
			source->last_ok_ms = now;
			source->error[0] = '\0';
			return;
		}
	}
	if (source->has_last && now - source->last_ok_ms <= MODEM_STALE_MS) {
		source->available = true;
		snprintf(source->error, sizeof(source->error),
			 "modem read failed; using cached reading");
	} else {
		source->available = false;
		snprintf(source->error, sizeof(source->error),
			 "modem temperature unavailable");
	}
}

static void refresh_sources(struct fan_runtime *runtime, bool force)
{
	int64_t now = monotonic_ms();
	size_t i;

	for (i = 0; i < runtime->source_count; i++)
		refresh_source(runtime, &runtime->sources[i], now, force);
}

static struct temp_source *effective_source(struct fan_runtime *runtime,
					    int64_t *temp_mc)
{
	struct temp_source *best = NULL;
	size_t i;

	for (i = 0; i < runtime->source_count; i++) {
		struct temp_source *source = &runtime->sources[i];

		if (!source->selected || !source->available)
			continue;
		if (!best || source->temp_mc > best->temp_mc)
			best = source;
	}
	if (best)
		*temp_mc = best->temp_mc;
	return best;
}

static void write_sources_json(FILE *stream, const struct fan_runtime *runtime,
			       const char *driving_id)
{
	size_t i;

	fputc('[', stream);
	for (i = 0; i < runtime->source_count; i++) {
		const struct temp_source *source = &runtime->sources[i];
		bool driving = driving_id && strcmp(source->id, driving_id) == 0;

		if (i)
			fputc(',', stream);
		fputs("{\"id\":", stream);
		json_write_string(stream, source->id);
		fputs(",\"kind\":", stream);
		json_write_string(stream, source->kind_name);
		fputs(",\"name\":", stream);
		json_write_string(stream, source->name);
		fputs(",\"detail\":", stream);
		json_write_string(stream, source->detail);
		fputs(",\"selected\":", stream);
		json_write_bool(stream, source->selected);
		fputs(",\"available\":", stream);
		json_write_bool(stream, source->available);
		fputs(",\"temp_c\":", stream);
		json_write_temp(stream, source->available, source->temp_mc);
		fputs(",\"temp_mc\":", stream);
		if (source->available)
			fprintf(stream, "%lld", (long long)source->temp_mc);
		else
			fputs("null", stream);
		fputs(",\"driving\":", stream);
		json_write_bool(stream, driving);
		fputs(",\"error\":", stream);
		json_write_string(stream, source->error);
		fputc('}', stream);
	}
	fputc(']', stream);
}

static int resolve_cpu_thermal(const struct fan_config *config, char *result,
			       size_t result_size)
{
	if (is_auto(config->thermal_file))
		return discover_thermal_file(config, result, result_size);
	if (copy_string(result, result_size, config->thermal_file) ||
	    access(result, R_OK))
		return -1;
	return 0;
}

static void write_json_status(const struct fan_runtime *runtime,
			      const struct fan_config *config, int64_t temp_mc,
			      int pwm, long rpm, const char *error, const char *state,
			      const struct temp_source *driving)
{
	char temporary[PATH_MAX];
	FILE *stream;
	int fd;

	if (!status_json_file[0])
		return;
	if (snprintf(temporary, sizeof(temporary), "%s.%ld", status_json_file,
		     (long)getpid()) >= (int)sizeof(temporary))
		return;
	fd = open(temporary, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
	if (fd < 0)
		return;
	stream = fdopen(fd, "w");
	if (!stream) {
		close(fd);
		unlink(temporary);
		return;
	}

	fputs("{\"v\":1,\"ts\":", stream);
	fprintf(stream, "%ld", (long)time(NULL));
	fputs(",\"running\":true,\"status\":", stream);
	json_write_string(stream, state);
	fputs(",\"fan_active\":", stream);
	json_write_bool(stream, runtime->fan_active);
	fputs(",\"temperature_mc\":", stream);
	if (driving)
		fprintf(stream, "%lld", (long long)temp_mc);
	else
		fputs("null", stream);
	fputs(",\"temperature_c\":", stream);
	json_write_temp(stream, driving != NULL, temp_mc);
	fputs(",\"driving_source\":", stream);
	json_write_string(stream, driving ? driving->id : "");
	fputs(",\"pwm\":", stream);
	fprintf(stream, "%d,\"pwm_max\":255,\"pwm_pct\":", pwm);
	json_write_pwm_pct(stream, pwm);
	fputs(",\"rpm\":", stream);
	if (rpm >= 0)
		fprintf(stream, "%ld", rpm);
	else
		fputs("null", stream);
	fputs(",\"error\":", stream);
	json_write_string(stream, error ? error : "");
	fputs(",\"fault\":", stream);
	json_write_string(stream, state && strcmp(state, "failsafe") == 0 ?
			  "no-temperature-source" : "");
	fputs(",\"sources\":", stream);
	write_sources_json(stream, runtime, driving ? driving->id : NULL);
	fputs(",\"fan_file\":", stream);
	json_write_string(stream, runtime->fan_file);
	fputs(",\"curve\":{\"start_c\":", stream);
	fprintf(stream, "%d,\"full_c\":%d,\"hysteresis\":%d,\"start_pwm\":%d,",
		config->start_temp, config->full_speed_temp, config->hysteresis,
		config->start_pwm);
	fprintf(stream, "\"max_pwm\":%d,\"interval\":%d,\"kick_pwm\":%d,",
		config->max_pwm, config->interval, config->kick_pwm);
	fprintf(stream, "\"kick_ms\":%d,\"fail_safe_pwm\":%d,\"exit_pwm\":%d}",
		config->kick_ms, config->fail_safe_pwm, config->exit_pwm);
	fputs("}\n", stream);
	if (fclose(stream) || rename(temporary, status_json_file))
		unlink(temporary);
}

static int probe_sources(const struct fan_config *config)
{
	struct fan_runtime runtime;

	memset(&runtime, 0, sizeof(runtime));
	runtime.kernel_lock_fd = -1;
	if (resolve_cpu_thermal(config, runtime.thermal_file,
				sizeof(runtime.thermal_file)))
		runtime.thermal_file[0] = '\0';
	build_sources(config, &runtime);
	refresh_sources(&runtime, true);
	printf("{\"v\":0,\"ts\":%ld,\"running\":false,\"status\":\"probe\",\"sources\":",
	       (long)time(NULL));
	write_sources_json(stdout, &runtime, NULL);
	fputs("}\n", stdout);
	fflush(stdout);
	return 0;
}

static bool is_cooling_state_path(const char *path)
{
	return strstr(path, "/cooling_device") &&
	       strcmp(strrchr(path, '/') ? strrchr(path, '/') + 1 : path,
		      "cur_state") == 0;
}

static int resolve_paths(const struct fan_config *config,
			 struct fan_runtime *runtime)
{
	memset(runtime, 0, sizeof(*runtime));
	runtime->kernel_lock_fd = -1;
	copy_string(runtime->enable_file, sizeof(runtime->enable_file),
		    config->enable_file);

	if (resolve_cpu_thermal(config, runtime->thermal_file,
				sizeof(runtime->thermal_file))) {
		runtime->thermal_file[0] = '\0';
		if (!config->source_count) {
			syslog(LOG_ERR, "no readable thermal sensor was found");
			return -1;
		}
		syslog(LOG_WARNING, "cpu temperature source unavailable; using configured sources");
	}

	if (is_auto(config->fan_file)) {
		if (discover_fan_file(config, runtime)) {
			syslog(LOG_ERR, "no writable hwmon PWM output was found");
			return -1;
		}
	} else {
		if (is_cooling_state_path(config->fan_file)) {
			syslog(LOG_ERR,
			       "%s is a discrete cooling state, not a continuous PWM output",
			       config->fan_file);
			return -1;
		}
		if (copy_string(runtime->fan_file, sizeof(runtime->fan_file),
				config->fan_file) || access(runtime->fan_file, R_OK | W_OK)) {
			syslog(LOG_ERR, "PWM output is not readable and writable: %s",
			       config->fan_file);
			return -1;
		}
		if (derive_fan_paths(runtime->fan_file, runtime)) {
			syslog(LOG_ERR, "failed to derive controls for PWM output: %s",
			       runtime->fan_file);
			return -1;
		}
	}

	if (!is_auto(config->enable_file)) {
		if (copy_string(runtime->enable_file, sizeof(runtime->enable_file),
				config->enable_file) || access(runtime->enable_file, W_OK)) {
			syslog(LOG_ERR, "PWM enable control is not writable: %s",
			       config->enable_file);
			return -1;
		}
	}

	build_sources(config, runtime);
	return 0;
}

static int append_kernel_trip(struct fan_runtime *runtime, const char *path,
			      int temperature)
{
	struct kernel_trip *trips;
	size_t i;

	for (i = 0; i < runtime->kernel_trip_count; i++)
		if (strcmp(runtime->kernel_trips[i].path, path) == 0)
			return 0;

	trips = realloc(runtime->kernel_trips,
			(runtime->kernel_trip_count + 1) * sizeof(*trips));
	if (!trips)
		return -1;
	runtime->kernel_trips = trips;
	if (copy_string(trips[runtime->kernel_trip_count].path, PATH_MAX, path))
		return -1;
	trips[runtime->kernel_trip_count++].temperature = temperature;
	return 0;
}

static int restore_kernel_trips(struct fan_runtime *runtime)
{
	bool failed = false;
	size_t i;

	if (!runtime->kernel_state_saved)
		return 0;

	for (i = 0; i < runtime->kernel_trip_count; i++) {
		const struct kernel_trip *trip = &runtime->kernel_trips[i];
		long current;

		if (read_long_file(trip->path, &current)) {
			if (errno == ENOENT)
				continue;
		} else if (current != THERMAL_TEMP_INVALID) {
			/* Preserve changes made by another administrator. */
			continue;
		} else if (!write_long_file(trip->path, trip->temperature)) {
			continue;
		}
		syslog(LOG_ERR, "failed to restore kernel fan trip %s: %s",
		       trip->path, strerror(errno));
		failed = true;
	}
	if (failed || (unlink(runtime->kernel_state_file) && errno != ENOENT))
		return -1;

	free(runtime->kernel_trips);
	runtime->kernel_trips = NULL;
	runtime->kernel_trip_count = 0;
	runtime->kernel_state_saved = false;
	return 0;
}

static int load_kernel_state(struct fan_runtime *runtime)
{
	char line[PATH_MAX + 64];
	FILE *stream;
	int result = 0;

	stream = fopen(runtime->kernel_state_file, "r");
	if (!stream)
		return errno == ENOENT ? 0 : -1;

	while (fgets(line, sizeof(line), stream)) {
		int temperature, offset = 0, zone, trip, length = 0;
		const char *path;
		size_t root_length = strlen(sysfs_root);

		line[strcspn(line, "\r\n")] = '\0';
		if (sscanf(line, "%d %n", &temperature, &offset) != 1 ||
		    temperature <= THERMAL_TEMP_INVALID)
			goto invalid;
		path = line + offset;
		if (strncmp(path, sysfs_root, root_length) ||
		    sscanf(path + root_length,
			   "/class/thermal/thermal_zone%d/trip_point_%d_temp%n",
			   &zone, &trip, &length) != 2 ||
		    zone < 0 || trip < 0 || path[root_length + length] ||
		    append_kernel_trip(runtime, path, temperature))
			goto invalid;
		continue;
invalid:
		syslog(LOG_ERR, "invalid kernel fan state in %s",
		       runtime->kernel_state_file);
		result = -1;
		break;
	}
	if (ferror(stream))
		result = -1;
	fclose(stream);
	if (!result)
		runtime->kernel_state_saved = true;
	return result;
}

static int save_kernel_state(struct fan_runtime *runtime)
{
	char temporary[PATH_MAX];
	FILE *stream;
	bool failed = false;
	size_t i;
	int fd;

	if (snprintf(temporary, sizeof(temporary), "%s.%ld",
		     runtime->kernel_state_file, (long)getpid()) >= (int)sizeof(temporary))
		return -1;
	fd = open(temporary, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
	if (fd < 0)
		return -1;
	stream = fdopen(fd, "w");
	if (!stream) {
		close(fd);
		unlink(temporary);
		return -1;
	}
	for (i = 0; i < runtime->kernel_trip_count; i++)
		if (fprintf(stream, "%d %s\n", runtime->kernel_trips[i].temperature,
			    runtime->kernel_trips[i].path) < 0)
			failed = true;
	if (fflush(stream) || fsync(fd))
		failed = true;
	if (fclose(stream))
		failed = true;
	if (failed || rename(temporary, runtime->kernel_state_file)) {
		unlink(temporary);
		return -1;
	}
	runtime->kernel_state_saved = true;
	return 0;
}

/* Cooling devices have no hwmon/OF link in sysfs. Only infer a unique pair. */
static int find_kernel_cooling_device(const struct fan_config *config,
				      const struct fan_runtime *runtime,
				      char *result, size_t size)
{
	char pattern[PATH_MAX], path[PATH_MAX], name[128];
	glob_t paths = { 0 };
	char *slash;
	int fan_count = 0, cooling_count = 0;
	size_t i;

	if (strcmp(config->cooling_device, "none") == 0)
		return 0;
	if (!is_auto(config->cooling_device))
		return copy_string(result, size, config->cooling_device) ? -1 : 1;

	if (copy_string(path, sizeof(path), runtime->fan_file))
		return -1;
	slash = strrchr(path, '/');
	if (!slash || copy_string(slash + 1, sizeof(path) - (size_t)(slash + 1 - path),
				 "name") || read_text_file(path, name, sizeof(name)) ||
	    strcmp(name, "pwmfan"))
		return 0;

	if (snprintf(pattern, sizeof(pattern), "%s/class/hwmon/hwmon*/name",
		     sysfs_root) >= (int)sizeof(pattern))
		return -1;
	if (glob(pattern, 0, NULL, &paths) == 0) {
		for (i = 0; i < paths.gl_pathc; i++)
			if (!read_text_file(paths.gl_pathv[i], name, sizeof(name)) &&
			    strcmp(name, "pwmfan") == 0)
				fan_count++;
	}
	globfree(&paths);
	memset(&paths, 0, sizeof(paths));
	if (snprintf(pattern, sizeof(pattern), "%s/class/thermal/cooling_device*/type",
		     sysfs_root) >= (int)sizeof(pattern))
		return -1;
	if (glob(pattern, 0, NULL, &paths) == 0) {
		for (i = 0; i < paths.gl_pathc; i++) {
			if (read_text_file(paths.gl_pathv[i], name, sizeof(name)) ||
			    strcmp(name, "pwm-fan"))
				continue;
			if (copy_string(result, size, paths.gl_pathv[i])) {
				globfree(&paths);
				return -1;
			}
			*strrchr(result, '/') = '\0';
			cooling_count++;
		}
	}
	globfree(&paths);
	if (!cooling_count)
		return 0;
	if (fan_count != 1 || cooling_count != 1) {
		syslog(LOG_ERR, "multiple PWM fans or cooling devices; select cooling_device explicitly");
		return -1;
	}
	return 1;
}

static bool is_cooling_binding(const char *path)
{
	const char *name = strrchr(path, '/');
	int index;
	char trailing;

	return name && sscanf(name + 1, "cdev%d%c", &index, &trailing) == 1 && index >= 0;
}

static int collect_kernel_trips(const char *cooling_device, struct fan_runtime *runtime)
{
	char pattern[PATH_MAX], path[PATH_MAX], zone[PATH_MAX], type[128];
	struct stat selected, bound;
	glob_t bindings = { 0 };
	int result = -1;
	size_t i, j;

	if (stat(cooling_device, &selected))
		return -1;
	if (snprintf(pattern, sizeof(pattern), "%s/class/thermal/thermal_zone*/cdev*",
		     sysfs_root) >= (int)sizeof(pattern))
		return -1;
	if (glob(pattern, 0, NULL, &bindings))
		return 0;

	for (i = 0; i < bindings.gl_pathc; i++) {
		const char *binding = bindings.gl_pathv[i];
		long trip, temperature;

		if (!is_cooling_binding(binding) || stat(binding, &bound) ||
		    selected.st_dev != bound.st_dev || selected.st_ino != bound.st_ino)
			continue;
		if (snprintf(path, sizeof(path), "%s_trip_point", binding) >= (int)sizeof(path) ||
		    read_long_file(path, &trip) || trip < 0 || trip > INT_MAX ||
		    copy_string(zone, sizeof(zone), binding))
			goto out;
		*strrchr(zone, '/') = '\0';
		if (snprintf(path, sizeof(path), "%s/policy", zone) >= (int)sizeof(path) ||
		    read_text_file(path, type, sizeof(type)))
			goto out;
		if (strcmp(type, "user_space") == 0)
			continue;
		if (strcmp(type, "step_wise")) {
			syslog(LOG_ERR, "cannot take over fan from kernel governor %s in %s", type, zone);
			goto out;
		}
		if (snprintf(path, sizeof(path), "%s/trip_point_%ld_type", zone, trip) >=
		    (int)sizeof(path) || read_text_file(path, type, sizeof(type)))
			goto out;
		if (strcmp(type, "active")) {
			syslog(LOG_ERR, "refusing to disable %s fan trip in %s", type, zone);
			goto out;
		}
		/* A trip may also control CPU frequency or another fan. Leave it alone. */
		for (j = 0; j < bindings.gl_pathc; j++) {
			const char *other = bindings.gl_pathv[j];
			long other_trip;

			if (!is_cooling_binding(other) || strncmp(other, zone, strlen(zone)) ||
			    other[strlen(zone)] != '/' || stat(other, &bound) ||
			    (selected.st_dev == bound.st_dev && selected.st_ino == bound.st_ino))
				continue;
			if (snprintf(path, sizeof(path), "%s_trip_point", other) >= (int)sizeof(path) ||
			    read_long_file(path, &other_trip))
				goto out;
			if (other_trip == trip) {
				syslog(LOG_ERR, "fan trip %ld in %s is shared with another cooling device", trip, zone);
				goto out;
			}
		}
		if (snprintf(path, sizeof(path), "%s/trip_point_%ld_temp", zone, trip) >=
		    (int)sizeof(path) || read_long_file(path, &temperature))
			goto out;
		if (temperature == THERMAL_TEMP_INVALID)
			continue;
		if (temperature <= THERMAL_TEMP_INVALID || temperature > INT_MAX ||
		    access(path, W_OK) || append_kernel_trip(runtime, path, (int)temperature))
			goto out;
	}
	result = 0;
out:
	globfree(&bindings);
	return result;
}

static int claim_kernel_fan_control(const struct fan_config *config,
				   struct fan_runtime *runtime)
{
	char path[PATH_MAX];
	struct flock lock = { .l_type = F_WRLCK, .l_whence = SEEK_SET };
	int found;
	size_t i;

	if (snprintf(runtime->kernel_state_file, sizeof(runtime->kernel_state_file),
		     "%s.thermal", status_file) >= (int)sizeof(runtime->kernel_state_file) ||
	    snprintf(path, sizeof(path), "%s.lock", status_file) >= (int)sizeof(path))
		return -1;
	runtime->kernel_lock_fd = open(path, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
	if (runtime->kernel_lock_fd < 0 || fcntl(runtime->kernel_lock_fd, F_SETLK, &lock)) {
		syslog(LOG_ERR, "cannot lock controller state %s: %s", path, strerror(errno));
		return -1;
	}
	/* Recover the original thresholds if an earlier process was killed. */
	if (load_kernel_state(runtime) || restore_kernel_trips(runtime))
		return -1;
	found = find_kernel_cooling_device(config, runtime, path, sizeof(path));
	if (found <= 0)
		return found;
	if (collect_kernel_trips(path, runtime))
		return -1;
	if (!runtime->kernel_trip_count)
		return 0;
	/* Persist every original value before changing any sysfs attributes. */
	if (save_kernel_state(runtime))
		return -1;
	for (i = 0; i < runtime->kernel_trip_count; i++) {
		long temperature;

		if (write_long_file(runtime->kernel_trips[i].path, THERMAL_TEMP_INVALID)) {
			syslog(LOG_ERR, "failed to pause kernel fan trip %s: %s",
			       runtime->kernel_trips[i].path, strerror(errno));
			return -1;
		}
		if (read_long_file(runtime->kernel_trips[i].path, &temperature) ||
		    temperature != THERMAL_TEMP_INVALID) {
			syslog(LOG_ERR, "kernel did not pause fan trip %s",
			       runtime->kernel_trips[i].path);
			return -1;
		}
	}
	syslog(LOG_NOTICE, "paused %zu kernel fan trips; hot, critical and passive trips remain active",
	       runtime->kernel_trip_count);
	return 0;
}

static int calculate_pwm(const struct fan_config *config, int64_t temp_mc,
			 bool fan_active)
{
	int64_t start_mc = (int64_t)config->start_temp * 1000;
	int64_t stop_mc = (int64_t)(config->start_temp - config->hysteresis) * 1000;
	int64_t full_mc = (int64_t)config->full_speed_temp * 1000;
	int64_t pwm;

	if ((!fan_active && temp_mc < start_mc) ||
	    (fan_active && temp_mc <= stop_mc))
		return 0;
	if (temp_mc <= start_mc)
		return config->start_pwm;
	if (temp_mc >= full_mc)
		return config->max_pwm;

	pwm = config->start_pwm +
	      (temp_mc - start_mc) * (config->max_pwm - config->start_pwm) /
	      (full_mc - start_mc);
	return (int)pwm;
}

static int set_pwm(const struct fan_runtime *runtime, int pwm)
{
	if (write_long_file(runtime->fan_file, pwm)) {
		syslog(LOG_ERR, "failed to write PWM %d to %s: %s", pwm,
		       runtime->fan_file, strerror(errno));
		return -1;
	}
	return 0;
}

static void write_statuses(const struct fan_runtime *runtime,
			   const struct fan_config *config, int64_t temp_mc,
			   int pwm, long rpm, const char *error, const char *state,
			   const struct temp_source *driving)
{
	char temporary[PATH_MAX];
	FILE *stream;

	if (snprintf(temporary, sizeof(temporary), "%s.%ld", status_file,
		     (long)getpid()) < (int)sizeof(temporary)) {
		stream = fopen(temporary, "w");
		if (stream) {
			fprintf(stream,
				"running=1\n"
				"fan_active=%d\n"
				"temperature_mc=%lld\n"
				"pwm=%d\n"
				"rpm=%ld\n"
				"thermal_file=%s\n"
				"fan_file=%s\n"
				"driving_source=%s\n"
				"status=%s\n"
				"error=%s\n",
				runtime->fan_active ? 1 : 0, (long long)temp_mc, pwm, rpm,
				runtime->thermal_file, runtime->fan_file,
				driving ? driving->id : "", state ? state : "",
				error ? error : "");
			if (fclose(stream) || rename(temporary, status_file))
				unlink(temporary);
		}
	}
	write_json_status(runtime, config, temp_mc, pwm, rpm, error, state, driving);
}

static void signal_handler(int signal_number)
{
	(void)signal_number;
	stop_requested = 1;
}

static int install_signal_handlers(void)
{
	struct sigaction action = {
		.sa_handler = signal_handler,
	};

	sigemptyset(&action.sa_mask);
	return sigaction(SIGINT, &action, NULL) ||
	       sigaction(SIGTERM, &action, NULL) ||
	       sigaction(SIGHUP, &action, NULL);
}

static void set_defaults(struct fan_config *config)
{
	memset(config, 0, sizeof(*config));
	copy_string(config->thermal_file, sizeof(config->thermal_file), AUTO_VALUE);
	copy_string(config->thermal_zone, sizeof(config->thermal_zone), AUTO_VALUE);
	copy_string(config->fan_file, sizeof(config->fan_file), AUTO_VALUE);
	copy_string(config->fan_hwmon, sizeof(config->fan_hwmon), AUTO_VALUE);
	copy_string(config->enable_file, sizeof(config->enable_file), AUTO_VALUE);
	copy_string(config->cooling_device, sizeof(config->cooling_device), AUTO_VALUE);
	config->start_temp = 45;
	config->full_speed_temp = 85;
	config->hysteresis = 3;
	config->start_pwm = 64;
	config->max_pwm = 255;
	config->kick_pwm = 255;
	config->kick_ms = 500;
	config->fail_safe_pwm = 255;
	config->exit_pwm = 255;
	config->temp_div = 1000;
	config->interval = 5;
}

static void parse_options(int argc, char **argv, struct fan_config *config)
{
	int option;

	while ((option = getopt(argc, argv, "T:Z:S:F:N:E:C:t:x:H:s:m:k:K:f:q:d:i:D1pvh")) != -1) {
		switch (option) {
		case 'T':
			if (copy_string(config->thermal_file,
					sizeof(config->thermal_file), optarg))
				exit(EXIT_FAILURE);
			break;
		case 'Z':
			if (copy_string(config->thermal_zone, sizeof(config->thermal_zone), optarg))
				exit(EXIT_FAILURE);
			break;
		case 'S':
			if (!valid_source_id(optarg) ||
			    config->source_count >= MAX_TEMP_SOURCES) {
				fprintf(stderr, "Invalid temperature source: %s\n", optarg);
				exit(EXIT_FAILURE);
			}
			copy_string(config->sources[config->source_count].id,
				    sizeof(config->sources[config->source_count].id), optarg);
			config->source_count++;
			break;
		case 'F':
			if (copy_string(config->fan_file, sizeof(config->fan_file), optarg))
				exit(EXIT_FAILURE);
			break;
		case 'N':
			if (copy_string(config->fan_hwmon, sizeof(config->fan_hwmon), optarg))
				exit(EXIT_FAILURE);
			break;
		case 'E':
			if (copy_string(config->enable_file, sizeof(config->enable_file), optarg))
				exit(EXIT_FAILURE);
			break;
		case 'C':
			if (copy_string(config->cooling_device, sizeof(config->cooling_device), optarg))
				exit(EXIT_FAILURE);
			break;
		case 't':
			config->start_temp = parse_int(optarg, -100, 200, "start temperature");
			break;
		case 'x':
			config->full_speed_temp = parse_int(optarg, -99, 250,
							   "full-speed temperature");
			break;
		case 'H':
			config->hysteresis = parse_int(optarg, 0, 50, "hysteresis");
			break;
		case 's':
			config->start_pwm = parse_int(optarg, 1, 255, "start PWM");
			break;
		case 'm':
			config->max_pwm = parse_int(optarg, 1, 255, "maximum PWM");
			break;
		case 'k':
			config->kick_pwm = parse_int(optarg, 0, 255, "kick PWM");
			break;
		case 'K':
			config->kick_ms = parse_int(optarg, 0, 10000, "kick duration");
			break;
		case 'f':
			config->fail_safe_pwm = parse_int(optarg, 0, 255, "fail-safe PWM");
			break;
		case 'q':
			config->exit_pwm = parse_int(optarg, 0, 255, "exit PWM");
			break;
		case 'd':
			config->temp_div = parse_int(optarg, 1, 1000000,
						     "temperature divisor");
			break;
		case 'i':
			config->interval = parse_int(optarg, 1, 300, "polling interval");
			break;
		case 'D':
			config->debug = true;
			break;
		case '1':
			config->once = true;
			break;
		case 'p':
			config->probe = true;
			break;
		case 'v':
			printf("%s %s\n", PROGRAM_NAME, PROGRAM_VERSION);
			exit(EXIT_SUCCESS);
		case 'h':
			usage(stdout, argv[0]);
			exit(EXIT_SUCCESS);
		default:
			usage(stderr, argv[0]);
			exit(EXIT_FAILURE);
		}
	}
}

static int validate_config(const struct fan_config *config)
{
	if (config->full_speed_temp <= config->start_temp) {
		fprintf(stderr, "Full-speed temperature must exceed start temperature\n");
		return -1;
	}
	if (config->start_pwm > config->max_pwm) {
		fprintf(stderr, "Start PWM must not exceed maximum PWM\n");
		return -1;
	}
	if (config->kick_ms && !config->kick_pwm) {
		fprintf(stderr, "Kick PWM must be non-zero when kick duration is enabled\n");
		return -1;
	}
	return 0;
}

int main(int argc, char **argv)
{
	struct fan_config config;
	struct fan_runtime runtime;
	const char *environment;
	bool sensor_failed = false;
	bool control_ready = false;
	int exit_code = EXIT_SUCCESS;

	set_defaults(&config);
	parse_options(argc, argv, &config);
	if (validate_config(&config))
		return EXIT_FAILURE;

	environment = getenv("FANCONTROL_SYSFS_ROOT");
	if (environment && environment[0])
		sysfs_root = environment;
	environment = getenv("FANCONTROL_STATUS_FILE");
	if (environment && environment[0])
		status_file = environment;
	environment = getenv("FANCONTROL_STATUS_JSON");
	if (environment && environment[0]) {
		if (copy_string(status_json_file, sizeof(status_json_file), environment))
			return EXIT_FAILURE;
	} else if (snprintf(status_json_file, sizeof(status_json_file), "%s.json",
			    status_file) >= (int)sizeof(status_json_file)) {
		return EXIT_FAILURE;
	}
	environment = getenv("FANCONTROL_MODEM_HELPER");
	if (environment && environment[0] && environment[0] == '/')
		modem_helper = environment;

	if (config.probe)
		return probe_sources(&config);


	openlog(PROGRAM_NAME, LOG_PID | LOG_CONS, LOG_DAEMON);
	if (install_signal_handlers()) {
		syslog(LOG_ERR, "failed to install signal handlers: %s", strerror(errno));
		return EXIT_FAILURE;
	}

	if (resolve_paths(&config, &runtime))
		return EXIT_FAILURE;

	if (claim_kernel_fan_control(&config, &runtime)) {
		syslog(LOG_ERR, "cannot safely take control of the fan from the kernel");
		if (runtime.kernel_state_saved)
			set_pwm(&runtime, config.fail_safe_pwm);
		exit_code = EXIT_FAILURE;
		goto cleanup;
	}
	control_ready = true;
	if (runtime.enable_file[0] && write_long_file(runtime.enable_file, 1)) {
		syslog(LOG_WARNING, "failed to select manual PWM mode through %s: %s",
		       runtime.enable_file, strerror(errno));
		exit_code = EXIT_FAILURE;
		goto cleanup;
	}

	refresh_sources(&runtime, true);
	syslog(LOG_NOTICE, "using %zu temperature source(s) and PWM output %s",
	       runtime.source_count, runtime.fan_file);

	while (!stop_requested) {
		struct temp_source *driving;
		long actual_pwm = -1;
		long rpm = -1;
		int64_t temp_mc = -1;
		int target_pwm;

		refresh_sources(&runtime, false);
		driving = effective_source(&runtime, &temp_mc);
		if (!driving) {
			target_pwm = config.fail_safe_pwm;
			if (set_pwm(&runtime, target_pwm)) {
				exit_code = EXIT_FAILURE;
				break;
			}
			runtime.fan_active = target_pwm > 0;
			write_statuses(&runtime, &config, -1, target_pwm, rpm,
				       "no-readable-selected-temperature-source",
				       "failsafe", NULL);
			if (!sensor_failed)
				syslog(LOG_ERR,
				       "no selected temperature source is readable; using fail-safe PWM %d",
				       target_pwm);
			sensor_failed = true;
		} else {
			if (sensor_failed)
				syslog(LOG_NOTICE, "a selected temperature source is readable again");
			sensor_failed = false;
			target_pwm = calculate_pwm(&config, temp_mc, runtime.fan_active);

			if (target_pwm > 0 && !runtime.fan_active &&
			    config.kick_pwm > 0 && config.kick_ms > 0) {
				if (set_pwm(&runtime, config.kick_pwm)) {
					exit_code = EXIT_FAILURE;
					break;
				}
				sleep_ms((unsigned int)config.kick_ms);
			}

			if (!stop_requested &&
			    (read_long_file(runtime.fan_file, &actual_pwm) ||
			     actual_pwm != target_pwm) && set_pwm(&runtime, target_pwm)) {
				exit_code = EXIT_FAILURE;
				break;
			}

			runtime.fan_active = target_pwm > 0;
			if (runtime.rpm_file[0])
				read_long_file(runtime.rpm_file, &rpm);
			write_statuses(&runtime, &config, temp_mc, target_pwm, rpm, NULL,
				       target_pwm > 0 ? "running" : "standby", driving);

			if (config.debug)
				syslog(LOG_DEBUG, "temperature=%lldmC source=%s pwm=%d rpm=%ld",
				       (long long)temp_mc, driving->id, target_pwm, rpm);
		}

		if (config.once)
			break;
		sleep_ms((unsigned int)config.interval * 1000);
	}

cleanup:
	if (control_ready && !config.once && set_pwm(&runtime, config.exit_pwm))
		exit_code = EXIT_FAILURE;
	if (restore_kernel_trips(&runtime))
		exit_code = EXIT_FAILURE;
	free(runtime.kernel_trips);
	if (runtime.kernel_lock_fd >= 0)
		close(runtime.kernel_lock_fd);
	if (control_ready) {
		unlink(status_file);
		unlink(status_json_file);
	}
	closelog();
	return exit_code;
}
