CPU instruction testing.

For use on real hardware, DOSBox-X, and any other emulator.

IBM PC versions are in dos86l/dos386f, PC-98 versions in d9886l/d98386f.


Programs (each writes its results to <NAME>.TXT, -n skips the final key wait):

  8086.EXE   8086/8088 and later, real mode
  286.EXE    286 real mode
  286P.EXE   286 protected mode
  386.EXE    386 real, protected and virtual 8086 mode, and VME/PVI on CPUs
             that have them
  MMX.EXE    MMX instructions (Pentium MMX and later): every instruction
             against C reference models, MMX/FPU register aliasing and tag
             word, CR0.EM/TS, prefixes, undefined encodings. Passes all
             groups on a real Pentium MMX (family 5 model 4 stepping 3).
  SSE.EXE    SSE instructions (Pentium III and later, real mode, no EMM386):
             every SSE instruction including the MMX extensions, against a
             soft-float reference with MXCSR flags, rounding modes, FTZ,
             masked and unmasked exceptions (#XM/#UD), NaN rules, FXSAVE/
             FXRSTOR/LDMXCSR, alignment, CR0.EM/TS and CR4, prefixes and
             undefined encodings. RCPPS/RSQRTPS are checked within the
             documented error, their exact results reported as checksums.
             -a also writes the RCPPS/RSQRTPS results for all 4096 top-12-bit
             inputs to APPROX.BIN. Passes all groups on a real Pentium III
             (family 6 model 8 stepping 6).
