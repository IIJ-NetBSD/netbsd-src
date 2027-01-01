/*	$NetBSD: clock.c,v 1.16 2027/01/01 09:26:00 tsutsui Exp $	*/

/*
 * Copyright (c) 2026, Miodrag Vallat.
 *
 * Permission to use, copy, modify, and distribute this software for any
 * purpose with or without fee is hereby granted, provided that the above
 * copyright notice and this permission notice appear in all copies.
 *
 * THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
 * WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
 * MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
 * ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
 * WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN
 * ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF
 * OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
 */

#include <sys/param.h>

#include <lib/libsa/stand.h>
#include <lib/libsa/net.h>

#include <hp300/stand/common/samachdep.h>
#include <hp300/hp300/clockreg.h>

/*
 * This returns the current time, in seconds, relative to an unknown
 * epoch. This does not matter as the returned value is only used to compute
 * time intervals.
 */
satime_t
getsecs(void)
{
	static int clksetup = 0;
	struct clkreg *clk = (struct clkreg *)IIOV(0x5F8000);
	static uint32_t wraparounds = 0;
	static uint32_t lastcount = (uint32_t)-1;
	uint32_t count2;

	if (clksetup == 0) {
		/* reset chip */
		clk->clk_cr2 = CLK_CR1;
		clk->clk_cr1 = CLK_RESET;
		/* enable timer 3, with / 8 prescaler */
		clk->clk_cr2 = CLK_CR3;
		clk->clk_cr3 = CLK_OENAB | 1;
		/* Initialize timer 2 as a free-running 16-bit down counter. */
		__asm volatile(" movpw %0,%1@(9)" : : "d" (0xffff), "a" (clk));
		/*
		 * Set up timer 3 to cause timer 2 to update every second.
		 * Note that timer 2 only updates every other timer 3
		 * wraparound, hence the extra / 2 in the computation below.
		 */
		__asm volatile(" movpw %0,%1@(13)" : :
		    "d" (1000000 / 8 / 2 / CLK_RESOLUTION - 1), "a" (clk));
		clk->clk_cr2 = CLK_CR1;
		clk->clk_cr1 = 0;
		clksetup = 1;
	}

	__asm volatile("clrl %0; movpw %1@(9),%0" : "=d" (count2) : "a" (clk));
	if (count2 > lastcount)
		wraparounds++;
	lastcount = count2;

	return (wraparounds + 1) * 0x10000 - count2;
}
