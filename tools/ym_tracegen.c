#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "trace_file.h"
#include "trace_generate.h"

/* Command line front end for the synthetic trace generator. */

#define YM_TRACEGEN_DEFAULT_OPERATIONS 1000000
#define YM_TRACEGEN_DEFAULT_SEED 1

static void print_usage(const char* program_name)
{
	fprintf(stderr, "usage: %s <kind> <output> [--operations=N] [--seed=S]\n", program_name);
	fprintf(stderr, "kinds: uniform, bimodal, webserver, producer_consumer\n");
}

int main(int argc, char** argv)
{
	if (argc < 3)
	{
		print_usage(argv[0]);
		return 1;
	}

	const char* kind = argv[1];
	const char* output_path = argv[2];
	size_t operations = YM_TRACEGEN_DEFAULT_OPERATIONS;
	uint64_t seed = YM_TRACEGEN_DEFAULT_SEED;

	for (int argument_index = 3; argument_index < argc; argument_index++)
	{
		const char* argument = argv[argument_index];
		if (strncmp(argument, "--operations=", 13) == 0)
			operations = (size_t) strtoull(argument + 13, NULL, 10);
		else if (strncmp(argument, "--seed=", 7) == 0)
			seed = strtoull(argument + 7, NULL, 10);
		else
		{
			print_usage(argv[0]);
			return 1;
		}
	}

	ym_trace_record_t* records = NULL;
	size_t count = 0;
	if (ym_trace_generate(kind, operations, seed, &records, &count) != 0)
	{
		print_usage(argv[0]);
		return 1;
	}

	int result = ym_trace_write(output_path, records, count);
	free(records);
	return result;
}