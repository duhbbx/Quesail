class QuesailCli < Formula
  desc "Quesail standalone Agent CLI, MCP server, and multi-dialect SQL compiler"
  homepage "https://github.com/duhbbx/Quesail"
  url "https://github.com/duhbbx/Quesail/archive/refs/tags/v0.59.39.tar.gz"
  version "0.59.39"
  license "Apache-2.0"
  head "https://github.com/duhbbx/Quesail.git", branch: "main"

  depends_on "cmake" => :build
  depends_on "ninja" => :build
  depends_on "qt"
  depends_on "sqlite"

  def install
    system "cmake", "-S", ".", "-B", "build", "-G", "Ninja",
           "-DBUILD_TESTING=OFF",
           "-DQUESAIL_BUILD_TESTS=OFF",
           "-DQUESAIL_WITH_JDBC=OFF",
           *std_cmake_args
    system "cmake", "--build", "build", "--target", "quesail-cli", "quesail-sql"
    bin.install "build/quesail-cli"
    bin.install "build/bin/quesail-sql"
    doc.install "LICENSE", "NOTICE"
  end

  test do
    assert_match version.to_s, shell_output("#{bin}/quesail-cli --version")
    assert_match "Usage:", shell_output("#{bin}/quesail-sql --help")
  end
end
