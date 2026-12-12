#!/bin/bash
# Generates updates.txt (default 3M updates, same format as market-data).
# Usage: gen-updates.sh [lines]
set -euo pipefail
cd "$(dirname "$0")"
n=${1:-3000000}
awk -v n="$n" 'BEGIN {
	split("IBM AMZN GOOGL NVDA MSFT AAPL META TSLA F BMW", s, " ");
	srand(42);
	for (i = 0; i < n; i++)
		printf "%s %d\n", s[int(rand() * 10) + 1], int(rand() * 1000) + 1;
	printf "\n";
}' >updates.txt
