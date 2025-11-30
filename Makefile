# Start development environment with live reloading
dev:
	./scripts/shoreman.sh

# Display the last 100 lines of development log with ANSI codes stripped
tail-log:
	@tail -100 dev.log | perl -pe 's/\e\[[0-9;]*m(?:\e\[K)?//g'

# Capture 10 seconds of serial monitor output
monitor-log:
	@./scripts/monitor-log.sh 10


