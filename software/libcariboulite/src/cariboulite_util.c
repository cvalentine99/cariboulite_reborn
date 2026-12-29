#ifndef ZF_LOG_LEVEL
    #define ZF_LOG_LEVEL ZF_LOG_VERBOSE
#endif

#define ZF_LOG_DEF_SRCLOC ZF_LOG_SRCLOC_LONG
#define ZF_LOG_TAG "CARIBOULITE Main"
#include "zf_log/zf_log.h"

#include <sys/types.h>
#include <unistd.h>

#include "cariboulite_setup.h"
#include "cariboulite_events.h"
#include "cariboulite.h"
#include "hat/hat.h"

#include <stdio.h>
#include <signal.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

//=======================================================================
// INTERNAL VARIABLES AND DEFINITIONS

static struct sigaction act;
static int signal_shown = 0;

// Program state structure
typedef struct
{
    // Arguments
    char *filename;
    int rx_channel;
    double frequency;
    float gain;
    float ppm_error;
    size_t samples_to_read;
    int force_fpga_prog;
    
    // State
    int sample_infinite;
    volatile sig_atomic_t program_running;
    int sys_type;
    size_t native_read_len;
    cariboulite_sample_complex_int16* buffer;
    cariboulite_sample_meta* metadata;
    cariboulite_radio_state_st *radio;
    FILE *file;
} prog_state_st;

static prog_state_st state = {0};

//=================================================
static int stop_program (void)
{
    if (state.program_running) ZF_LOGD("program termination requested");
    state.program_running = 0;
    return 0;
}

//=================================================
static void sighandler(void* context,
                       int signal_number,
                       siginfo_t *si)
{
    if (signal_shown != signal_number)
    {
        ZF_LOGI("Received signal %d", signal_number);
        signal_shown = signal_number;
    }

    switch (signal_number)
    {
        case SIGINT:
        case SIGHUP:
        case SIGTERM: stop_program(); break;
        // going on after a crash would only crash again
        case SIGABRT:
        case SIGILL:
        case SIGSEGV:
        case SIGBUS:
        case SIGFPE: signal(signal_number, SIG_DFL); raise(signal_number); break;
        default: break;
    }
}

//=================================================
static void init_program_state(void)
{
    state.filename = NULL;
    state.rx_channel = 0;       // low freq channel
    state.frequency = 915e6;
    state.gain = -1;            // AGC
    state.ppm_error = 0;
    state.samples_to_read = 0;  // infinite
    state.force_fpga_prog = 0;
    
    // state
    state.sample_infinite = 1;
    state.program_running = 1;
    state.sys_type = cariboulite_unknown;
    state.native_read_len = 1024 * 1024 / 8;
    state.buffer = NULL;
    state.metadata = NULL;
    state.radio = NULL;
    state.file = NULL;
}

//=======================================================================
static void usage(void)
{
	fprintf(stderr,
		"CaribouLite I/Q recorder\n"
		"Writes 4 million samples per second, 16 bit I and 16 bit Q each (16 MB per second)\n\n"
		"Usage:\t-c the RX channel to use (0: low, 1: high)\n"
        "\t-f frequency [Hz]\n"
		"\t[-g gain (default: -1 for agc)]\n"
		"\t[-p ppm_error (default: 0)]\n"
		"\t[-n number of samples to read (default: 0, infinite)]\n"
        "\t[-F force fpga reprogramming]\n"
		"\tfilename ('-' dumps samples to stdout)\n\n"
        "Example (CS16 files readable by 'inspectrum' analyzer):\n"
        "\t1. Sample S1G channel at 905MHz into filename capture.cs16\n"
        "\t\tcariboulite_util -c 0 -f 905000000 capture.cs16\n"
        "\t2. Sample HiF channel at 2410MHz into filename capture_hif.cs16\n"
        "\t\tcariboulite_util -c 1 -f 2410000000 capture_hif.cs16\n"
        "\t3. Sample S1G channel at 905MHz into filename capture.cs16, only 30000 samples\n"
        "\t\tcariboulite_util -c 0 -f 905000000 -n 30000 capture.cs16\n\n");
	exit(1);
}

//=======================================================================
static int check_inputs(void)
{
    state.sys_type = cariboulite_get_version();
    
    if (state.rx_channel != 0 && state.rx_channel != 1) 
    {
        ZF_LOGE("Radio selection incompatible [%d] (should be either '0' or '1')", state.rx_channel);
        return -1;
    }
    
    if (state.rx_channel == 0 && 
        (state.frequency < CARIBOULITE_S1G_MIN1 || state.frequency > CARIBOULITE_S1G_MAX2 ||
         (state.frequency > CARIBOULITE_S1G_MAX1 && state.frequency < CARIBOULITE_S1G_MIN2)) )
    {
        ZF_LOGE("S1G radio frequency (%.0f Hz) is out of the [%.0f .. %.0f, %.0f .. %.0f] MHz range", state.frequency,
            CARIBOULITE_S1G_MIN1/1e6, CARIBOULITE_S1G_MAX1/1e6, CARIBOULITE_S1G_MIN2/1e6, CARIBOULITE_S1G_MAX2/1e6);
        return -1;
    }
    
    if (state.rx_channel == 1 && state.sys_type == cariboulite_full &&
        (state.frequency < CARIBOULITE_6G_MIN || state.frequency > CARIBOULITE_6G_MAX))
    {
        ZF_LOGE("HiF (full) radio frequency (%.0f Hz) is out of the [%.0f .. %.0f] MHz range", state.frequency,
            CARIBOULITE_6G_MIN/1e6, CARIBOULITE_6G_MAX/1e6);
        return -1;
    }
    
    if (state.rx_channel == 1 && state.sys_type == cariboulite_ism &&
        (state.frequency < CARIBOULITE_2G4_MIN || state.frequency > CARIBOULITE_2G4_MAX))
    {
        ZF_LOGE("HiF (ISM) radio frequency (%.0f Hz) is out of the [%.0f .. %.0f] MHz range", state.frequency,
            CARIBOULITE_2G4_MIN/1e6, CARIBOULITE_2G4_MAX/1e6);
        return -1;
    }
    
    if ((state.gain < 0 || state.gain > 23.0*3.0) && state.gain != -1)
    {
        ZF_LOGE("Rx channel gain %.0f is incompatible (legal range: [%.0f .. %.0f] dB", state.gain,
            0.0, 23.0*3.0);
        return -1;
    }
    
    return 0;
}

//=================================================
int analyze_arguments(int argc, char *argv[])
{
    int opt;
    while ((opt = getopt(argc, argv, "c:f:g:p:n:F")) != -1) {
		switch (opt) {
		case 'c':
			state.rx_channel = (int)atoi(optarg);
            fprintf(stderr, "RX Channel = %d\n", state.rx_channel);
			break;
		case 'f':
			state.frequency = atof(optarg);
            fprintf(stderr, "Frequency = %.1f Hz\n", state.frequency);
			break;
		case 'g':
			state.gain = (int)(atof(optarg));
            if (state.gain == -1)
            {
                fprintf(stderr, "Rx Gain = AGC\n");
            }
            else 
            {
                fprintf(stderr, "Rx Gain = %.1f dB\n", state.gain);
            }
			break;
		case 'p':
			state.ppm_error = atof(optarg);
            fprintf(stderr, "PPM Error = %.2f\n", state.ppm_error);
			break;
		case 'n':
			state.samples_to_read = atoll(optarg) > 0 ? (size_t)atoll(optarg) : 0;
            state.sample_infinite = state.samples_to_read > 0 ? 0 : 1;
            
            if (state.sample_infinite) fprintf(stderr, "Infinite Read\n");
            else fprintf(stderr, "Number of samples: %zu\n", state.samples_to_read);
			break;
        case 'F':
			state.force_fpga_prog = 1;
            fprintf(stderr, "Force FPGA programming = %d\n", state.force_fpga_prog);
			break;
		default:
			usage();
            return -1;
			break;
		}
	}
    
    if (argc <= optind) 
    {
        usage();
        return -1;
    }
    else state.filename = argv[optind];
    return 0;
}

//=================================================
void release_system(void)
{
    cariboulite_radio_activate_channel(state.radio, cariboulite_channel_dir_rx, false);
    if (state.buffer) free (state.buffer);
    if (state.metadata) free (state.metadata);
    if (strcmp(state.filename, "-") != 0) 
    {
        if (state.file) fclose(state.file);
    }
    cariboulite_close();
}

//=================================================
int main(int argc, char *argv[])
{   
    // pre-init the program state
    //-------------------------------------
    init_program_state();
    
    // Analyze program opts
    //-------------------------------------
    if (analyze_arguments(argc, argv) != 0)
    {
        return 0;
    }

    // Init the program
    //-------------------------------------
    if (cariboulite_init(state.force_fpga_prog, cariboulite_log_level_none) != 0)
    {
        ZF_LOGE("driver init failed, terminating...");
        return -1;
    }

    // setup the signal handler
    cariboulite_register_signal_handler ( sighandler, NULL);
    signal(SIGPIPE, SIG_IGN);   // the program reading our output may end first

    // check the input arguments (done after init to identify system type)
    if (check_inputs() != 0)
    {
        cariboulite_close();
        return -1;
    }
    
    // get the correct radio from the possible two
    state.radio = cariboulite_get_radio((cariboulite_channel_en)(state.rx_channel));
    
    // Allocate rx buffer and metadata
    state.native_read_len = cariboulite_radio_get_native_mtu_size_samples(state.radio);
    state.buffer = malloc(sizeof(cariboulite_sample_complex_int16)*state.native_read_len);
    if (state.buffer == NULL)
    {
        ZF_LOGE("RX Buffer allocation failed");
        release_system();
        return -1;
    }

    state.metadata = malloc(sizeof(cariboulite_sample_meta)*state.native_read_len);
    if (state.metadata == NULL)
    {
        ZF_LOGE("Metadata allocation failed");
        release_system();
        return -1;
    }
    
    // Init the radio
    //-------------------------------------    
    // Set radio parameters
    // a crystal that is 1 ppm fast tunes 1 ppm too high
    double tune_frequency = state.frequency / (1.0 + state.ppm_error * 1e-6);
    if (cariboulite_radio_set_frequency(state.radio, true, &tune_frequency) != 0)
    {
        ZF_LOGE("Can't tune to %.0f Hz", state.frequency);
        release_system();
        return -1;
    }
    bool agc = state.gain == -1.0;
    cariboulite_radio_set_rx_gain_control(state.radio, agc, agc ? 0 : state.gain);
    cariboulite_radio_sync_information(state.radio);

    // Open the file for writing
    if(strcmp(state.filename, "-") == 0) 
    {
		state.file = stdout;
	}
    else
    {
		state.file = fopen(state.filename, "wb");
		if (!state.file) 
        {
            ZF_LOGE("Failed to open %s", state.filename);
            release_system();
            return -1;
        }
	}
    
    if (cariboulite_radio_activate_channel(state.radio, cariboulite_channel_dir_rx, true) != 0)
    {
        ZF_LOGE("Can't start receiving");
        release_system();
        return -1;
    }

    int exit_code = 0;
    int empty_reads = 0;
    while (state.program_running)
    {
        int ret = cariboulite_radio_read_samples(state.radio, state.buffer, state.metadata, state.native_read_len);
        if (!state.program_running) break;
        if (ret < 0)
        {
            ZF_LOGE("Reading samples failed (%d), quitting", ret);
            exit_code = -1;
            break;
        }
        if (ret == 0)
        {
            if (++empty_reads < 10) continue;
            ZF_LOGE("No samples are coming from the board, quitting");
            exit_code = -1;
            break;
        }
        empty_reads = 0;

        size_t count = ret;
        if (!state.sample_infinite && count > state.samples_to_read) count = state.samples_to_read;

        if (fwrite(state.buffer, sizeof(cariboulite_sample_complex_int16), count, state.file) != count)
        {
            // a reader that has seen enough is fine, a full disk is not
            if (errno != EPIPE)
            {
                ZF_LOGE("Writing failed (%s), quitting", strerror(errno));
                exit_code = -1;
            }
            break;
        }

        if (!state.sample_infinite)
        {
            state.samples_to_read -= count;
            if (state.samples_to_read == 0) break;
        }
    }

    // the last samples may still be waiting in memory
    if (exit_code == 0 && fflush(state.file) != 0 && errno != EPIPE)
    {
        ZF_LOGE("Writing failed (%s)", strerror(errno));
        exit_code = -1;
    }

    // close the driver and release resources
    release_system();
    return exit_code;
}
