#include "console.h"

#include <hal/keyboard/kb.h>
#include <lib/std/stdio.h>

#include "test_cmds/commands.h"
#include "test_cmds/crash.h"
#include "test_cmds/sleep.h"

/** Match a command name only at a token boundary.
 * @param line Input command line.
 * @param name Command name.
 * @return Nonzero when the line begins with the complete command name.
 * @copyright See LICENSE.md.
 * @date 2026-12-12 */
static int command_matches(const char *line, const char *name)
{
    while (*name != 0 && *line == *name) {
        ++line;
        ++name;
    }
    return *name == 0 &&
           (*line == 0 || *line == ' ' || *line == '\t');
}

/** Check whether a line begins with a registered filesystem command.
 * @param line Input command line.
 * @return Nonzero when a filesystem command is registered.
 * @copyright See LICENSE.md.
 * @date 2026-12-12 */
static int filesystem_command_registered(const char *line)
{
    static const char *commands[] = {
        "pwd", "cd", "ls", "cat", "touch", "mkdir", "write", "append",
        "stat", "devices", "mount", "mount-root", "mkfs", "format"
    };

    for (uint32_t i = 0; i < sizeof(commands) / sizeof(commands[0]); ++i)
        if (command_matches(line, commands[i]))
            return 1;
    return 0;
}

/** Read input and pass each completed line to the console command handlers.
 * @return None; runs until the exit command is entered.
 * @copyright See LICENSE.md.
 * @date 2026-11-25 */
void console(void)
{
    char buffer[128];
    int position = 0;
    int input_overflow = 0;

    printf("This console is the Tinos3c kernel Debug Console.\n");
    printf("Type 'help' to see available commands.\n");
    printf(">");

    while (1) {
        char character = read_char();

        if (!character) {
            continue;
        }

        if (character == '\b') {
            if (position > 0) {
                --position;
                putchar('\b');
                putchar(' ');
                putchar('\b');
            }
            input_overflow = 0;
            continue;
        }

        if (character == '\n') {
            buffer[position] = 0;
            printf("\n");

            if (input_overflow) {
                printf("Command too long (maximum %u characters).\n",
                       sizeof(buffer) - 1U);
            } else if (position > 0) {
                if (strcmp(buffer, "halt") == 0) {
                    while (1) {
                        asm volatile ("hlt");
                    }
                } else if (strcmp(buffer, "poweroff") == 0) {
                    system_shutdown();
                } else if (strcmp(buffer, "meminfo") == 0) {
                    console_cmd_meminfo();
                } else if (strcmp(buffer, "crash") == 0) {
                    crash();
                } else if (command_matches(buffer, "disk")) {
                    console_cmd_disk(buffer);
                } else if (strcmp(buffer, "massstorageinfo") == 0) {
                    console_cmd_massstorageinfo();
                } else if (command_matches(buffer, "disktest")) {
                    console_cmd_disktest(buffer + 8);
                } else if (strcmp(buffer, "help") == 0) {
                    console_cmd_help();
                } else if (strcmp(buffer, "exit") == 0) {
                    break;
                } else if (filesystem_command_registered(buffer)) {
                    console_cmd_filesystem(buffer);
                } else {
                    printf("Unknown command: %s\n", buffer);
                }
            }

            scroll_screen();
            printf(">");
            position = 0;
            input_overflow = 0;
            continue;
        }

        if (position < (int)sizeof(buffer) - 1) {
            buffer[position++] = character;
            putchar(character);
        } else {
            input_overflow = 1;
        }
    }
}
