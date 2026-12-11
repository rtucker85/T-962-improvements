/****************************************************************************
 * t962-apps/bringup/bringup_main.c
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * First program to run on the T-962 under NuttX.  It does not touch the
 * heater or fans (the board keeps them off); it only shows that the OS,
 * the console and the timer tick work and how much RAM is left.
 *
 ****************************************************************************/

/****************************************************************************
 * Included Files
 ****************************************************************************/

#include <nuttx/config.h>

#include <malloc.h>
#include <stdio.h>
#include <time.h>
#include <unistd.h>

/****************************************************************************
 * Private Functions
 ****************************************************************************/

static void show_heap(const char *tag)
{
  struct mallinfo mi = mallinfo();

  printf("%s heap: arena %d, used %d, free %d, largest %d\n",
         tag, mi.arena, mi.uordblks, mi.fordblks, mi.mxordblk);
}

/****************************************************************************
 * Public Functions
 ****************************************************************************/

int main(int argc, char *argv[])
{
  struct timespec ts;

  printf("\nT-962 NuttX bring-up\n");
  show_heap("boot");

  for (; ; )
    {
      sleep(CONFIG_T962_BRINGUP_PERIOD);
      clock_gettime(CLOCK_MONOTONIC, &ts);
      printf("up %lus, ", (unsigned long)ts.tv_sec);
      show_heap("now");
    }

  return 0;
}
