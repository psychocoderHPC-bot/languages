#!/bin/bash

# Please keep in language name alphabetic order in each list


function compile_languages {
  #       'Language name' 'Directory that should exist' 'Command line'
  compile 'Alpaka' 'alpaka' 'cmake -S alpaka -B alpaka/build -DCMAKE_BUILD_TYPE=Release -Dalpaka_HOST_MemPinningCanFail=ON $(command -v nvcc >/dev/null 2>&1 && printf "%s" "-Dalpaka_DEP_CUDA=ON -DCMAKE_CUDA_ARCHITECTURES=${ALPAKA_CUDA_ARCH:-native}") && cmake --build alpaka/build -j'
  compile 'C' 'c' 'gcc -O3 -I../lib/c -c ../lib/c/benchmark.c -o c/benchmark.o && gcc -O3 -I../lib/c c/benchmark.o c/*.c -o c/run -lm'
  compile 'Clojure' 'clojure' '(cd clojure && mkdir -p classes && clojure -M -e "(compile (quote run))")'
  compile 'Clojure Native' 'clojure-native-image' '(cd clojure-native-image ; clojure -M:native-image-run --pgo-instrument -march=native) ; ./clojure-native-image/run -XX:ProfilesDumpFile=clojure-native-image/run.iprof 10000 2000 $(./check-output.sh -i) && (cd clojure-native-image ; clojure -M:native-image-run --pgo=run.iprof -march=native)'
  compile 'Crystal' 'crystal' 'crystal build --release --mcpu native crystal/run.cr -o crystal/run'
  compile 'C++' 'cpp' 'g++ -march=native -std=c++23 -O3 -Ofast -I../lib/cpp cpp/run.cpp -o cpp/run'
  compile 'C#' 'csharp' 'dotnet publish csharp/in-process -o csharp/in-process/code'
  compile 'C# AOT' 'csharp' 'dotnet publish csharp/in-process -o csharp/in-process/code-aot /p:PublishAot=true /p:OptimizationPreference=Speed /p:IlcInstructionSet=native'
  compile 'Fortran' 'fortran' 'gfortran -O3 -J../lib/fortran ../lib/fortran/benchmark.f90 fortran/*.f90 -o fortran/run'
  compile 'Gleam' 'maelg' '(cd maelg && gleam build --target erlang)'
  compile 'Java' 'jvm' 'javac -cp ../lib/java jvm/*.java'
  compile 'Java Native' 'java-native-image' '(cd java-native-image ; native-image -cp ..:../../lib/java --no-fallback -O3 --pgo-instrument -march=native jvm.run) && ./java-native-image/jvm.run -XX:ProfilesDumpFile=java-native-image/run.iprof 10000 2000 $(./check-output.sh -i) && (cd java-native-image ; native-image -cp ..:../../lib/java -O3 --pgo=run.iprof -march=native jvm.run -o run)'
  compile 'Kotlin' 'kotlin' 'javac ../lib/java/*/*.java && kotlinc -cp ../lib/java kotlin/*.kt -d kotlin'
  compile 'Objective C' 'objc' 'clang -O3 -I../lib/c -framework Foundation objc/*.m ../lib/c/benchmark.c -o objc/run'
  compile 'Racket' 'racket' '(cd racket && raco make run.rkt && raco demod -o run.zo run.rkt && raco exe -o run run.zo)'
  compile 'Rust' 'rust' 'cargo build --manifest-path rust/Cargo.toml --release'
  compile 'Swift' 'swift' 'swiftc -O -parse-as-library -Xcc -funroll-loops -Xcc -march=native -Xcc -ftree-vectorize -Xcc -ffast-math swift/*.swift ../lib/swift/benchmark.swift -o swift/run'
  compile 'Zig' 'zig' 'zig build --build-file zig/build.zig --prefix ${PWD}/zig/zig-out --cache-dir ${PWD}/zig/.zig-cache --release=fast'
}

function run_languages {
  #   'Language name' 'File that should exist' 'Command line'
  if [ -x ./alpaka/build/run ]; then
    local backend_list
    if ! backend_list="$(./alpaka/build/run --list)"; then
      echo "Failed to list Alpaka backends" >&2
      return 1
    fi
    if [ -z "${backend_list}" ]; then
      echo "No Alpaka backends available" >&2
      return 1
    fi
    local name backend cmd
    while IFS=$'\t' read -r name backend; do
      cmd="./alpaka/build/run --backend $(printf '%q' "$backend")"
      run "$name" './alpaka/build/run' "$cmd"
    done < <(
      while IFS= read -r backend; do
        case "$backend" in
          host:cpu:cpuSerial) name='Alpaka' ;;
          cuda:nvidiaGpu:gpuCuda) name='Alpaka CUDA' ;;
          *) name="Alpaka $backend" ;;
        esac
        printf '%s\t%s\n' "$name" "$backend"
      done <<< "${backend_list}" | LC_ALL=C sort -t $'\t' -k1,1
    )
  else
    run 'Alpaka' './alpaka/build/run' './alpaka/build/run'
  fi
  run 'Babashka' 'bb/run.clj' 'bb bb/run.clj'
  run 'C' './c/run' './c/run'
  run 'Clojure' './clojure/classes/run.class' "java -cp clojure/classes:$(clojure -Spath) run"
  run 'Clojure Native' './clojure-native-image/run' './clojure-native-image/run'
  run "Crystal" "./crystal/run" "./crystal/run"
  run 'C++' './cpp/run' './cpp/run'
  run 'C#' './csharp/in-process/code/code' './csharp/in-process/code/code'
  run 'C# AOT' './csharp/in-process/code-aot/code' './csharp/in-process/code-aot/code'
  run 'Fortran' './fortran/run' './fortran/run'
  run 'Gleam' './maelg/build/dev/erlang/run/ebin/run.beam' "./maelg/run.sh"
  run 'Java' './jvm/run.class' 'java -cp .:../lib/java jvm.run'
  run 'Java Native' './java-native-image/run' './java-native-image/run'
  run 'Kotlin' './kotlin/RunKt.class' 'kotlin -cp kotlin:../lib/java RunKt'
  run 'Julia' './julia/run.jl' 'julia ./julia/run.jl'
  run 'Objective C' './objc/run' './objc/run'
  run 'Python' './py/run.py' 'python3.12 ./py/run.py'
  run 'Python JIT' './py-jit/run.py' 'python3.12 ./py-jit/run.py'
  run 'Racket' './racket/run' './racket/run'
  run 'Ruby' 'ruby/run.rb' 'ruby ruby/run.rb'
  run 'Ruby YJIT' './ruby/code.rb' 'ruby --yjit ./ruby/run.rb'
  run 'Rust' './rust/target/release/run' './rust/target/release/run'
  run 'Swift' './swift/run' './swift/run'
  run 'Zig' './zig/zig-out/bin/run' './zig/zig-out/bin/run'
}
