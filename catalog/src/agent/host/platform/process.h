#pragma once
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace uz::editor {

/// Fields of one message between the editor and a child, on one line of text.
std::string JoinFields(const std::vector<std::string>& fields);
std::vector<std::string> SplitFields(std::string_view line);

/// A program started by the editor: the game, a script or a plugin. It lives in a process of its own, so a crash or an
/// endless loop there never reaches the editor. Windows ends it when the editor ends, however the editor ends.
class ChildProcess {
public:
    ChildProcess();
    ~ChildProcess();
    ChildProcess(ChildProcess&&) noexcept;
    ChildProcess& operator=(ChildProcess&&) noexcept;

    /// The program runs in "folder", or in the one of the editor when it is empty. The same for its variables, which
    /// Windows takes as NAME=value, each one ended by a zero.
    bool Start(const std::filesystem::path& program, const std::vector<std::string>& arguments, const std::filesystem::path& folder = {}, const std::wstring& variables = {});
    /// The program gets a window of a terminal, where the person types. Nothing of it can be read here.
    bool StartInTerminal(const std::filesystem::path& program, const std::vector<std::string>& arguments, const std::wstring& variables = {});
    void Send(const std::vector<std::string>& fields);
    /// Sends one line of text as it is.
    void SendLine(const std::string& text);
    /// Sends plain text and closes the input, for programs that read all of it first.
    void SendAllAndClose(const std::string& text);
    /// Complete lines that arrived since the last call. Never waits.
    std::vector<std::string> ReadLines();
    bool IsRunning() const;
    /// Exit code of a program that ended, 0 while it runs.
    unsigned long ExitCode() const;
    unsigned long Id() const;
    /// See the function below. To call in every frame.
    void ComeFirst(bool isInUse);
    /// The other programs are served before this one and before what it starts from now on.
    void StandBack() const;
    /// Asks its windows to close, as the X of the title does.
    void AskToClose() const;
    void Kill();

private:
    /// Starts what is suspended, as a child of the editor.
    void Adopt(void* process, void* thread, unsigned long id);

    struct State;
    std::unique_ptr<State> m_state;
};

/// Something that only one program of this person does at a time. It is free again when that program ends, however it ends.
class Turn {
public:
    Turn() = default;
    ~Turn() { Give(); }
    Turn(const Turn&) = delete;
    Turn& operator=(const Turn&) = delete;
    /// False when another one has it.
    bool Take(const std::string& name);
    void Give();

private:
    void* m_handle = nullptr;
};

/// The line that starts a program, as the programs of Windows take it apart.
std::wstring CommandLineOf(const std::filesystem::path& program, const std::vector<std::string>& arguments);
/// Windows ends this process when the editor ends, however the editor ends.
void EndWithEditor(void* process);
/// Opens a program that goes on when the editor ends. Returns false when it did not start.
bool OpenProgram(const std::filesystem::path& program, const std::vector<std::string>& arguments);
/// This program, to start itself as a child.
std::filesystem::path OwnProgram();
unsigned long OwnId();
/// While the person uses the editor, Windows serves this process before the usual ones and at full speed. Without it a build
/// that takes every processor stops the view of the scene for up to seconds while the camera moves. Other programs that watch
/// over the computer slow down what has no window, as the engine of the view, so it is said again each second. To call in
/// every frame.
void ComeFirst(bool isInUse);
/// Python of the computer, empty when there is none.
std::filesystem::path FindPython();

} // namespace uz::editor
