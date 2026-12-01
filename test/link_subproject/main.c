/* Links against nd500_run alone and sets the machine up: see CMakeLists.txt here. */
#include <stdio.h>
#include <string.h>

#include "nd500_run.h"

static Nd500Machine machine;
static Nd500Cpu cpu;

int main(int argc, char **argv)
{
    nd500_run_machine_start(&machine, &cpu, NULL, 0);
    if (argc > 1)
    {
        Nd500RunRequest req;
        Nd500RunResult res;
        char why[256];
        memset(&req, 0, sizeof req);
        req.machine = &machine;
        req.cpu = &cpu;
        (void)nd500_run_program(&req, argv[1], &res, why, sizeof why);
    }
    nd500_run_machine_stop(&machine, &cpu);
    puts("link_subproject: linked and started");
    return 0;
}
