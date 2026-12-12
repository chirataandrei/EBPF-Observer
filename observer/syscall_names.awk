# Turn the __NR_* macros of <sys/syscall.h> (from "cc -E -dM") into a C
# table of syscall names indexed by number. Some architectures define a
# name through another macro (arm64: __NR_fcntl __NR3264_fcntl), so values
# are resolved after every macro has been read.
$1 == "#define" && $2 ~ /^__NR(3264)?_/ { val[$2] = $3 }
END {
	print "/* Generated from <sys/syscall.h> by syscall_names.awk. */"
	print "static const char *const syscall_names[] = {"
	for (m in val) {
		if (m !~ /^__NR_/ || m == "__NR_syscalls")
			continue
		v = val[m]
		for (i = 0; i < 4 && v in val; i++)
			v = val[v]
		if (v !~ /^[0-9]+$/ || v + 0 >= max)
			continue
		printf "\t[%d] = \"%s\",\n", v, substr(m, 6)
	}
	print "};"
}
