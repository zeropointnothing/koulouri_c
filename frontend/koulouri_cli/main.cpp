#include <algorithm>
#include <atomic>
#include <cstdio>
#include <deque>
#include <filesystem>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <variant>
#include <vector>
#include <signal.h>
#include "libkoulouri/logger.h"
#include "libkoulouri/metahandler.h"
#include "libkoulouri/player_gapless.h"
#include "koulouri_shared/alsasilencer.h"
#include "koulouri_shared/cmdparser.h"

std::atomic<bool> running = true;
std::mutex outputMutex;
std::atomic<int> volume = 70;
enum Action {
    NONE,
    PAUSE,
    RESUME,
    QUIT,
    VOLUP,
    VOLDOWN,
    SKIP
};
std::atomic<Action> action;

void handleSignal(int signal) {
    std::cout << "Recieved quit signal!" << std::endl;
    running.store(false);
    // exit(0); // Exit the program
}

void main_inputThread() {
    std::string input;
    while (running.load()) {

        if (!std::getline(std::cin, input)) {
            running = false;
            break;
        }
        if (input == "quit") {
            running = false;
        } else if (input == "vu") {
            action.store(Action::VOLUP);
        } else if (input == "vd") {
            action.store(Action::VOLDOWN);
        } else if (input == "pause") {
            action.store(Action::PAUSE);
        } else if (input == "resume") {
            action.store(Action::RESUME);
        } else if (input == "skip") {
            action.store(Action::SKIP);
        }
    }
}

void main_outputThread(Logger logger, std::deque<std::string> queue, bool shouldPreload) {
    AudioPlayer player;
    int preloaded = -1;
    size_t queueIndex = 0;

    logger.log(Logger::Level::INFO, "Playing: " + std::to_string(queue.size()) + " tracks");

    while (running.load()) {
        if (queueIndex >= queue.size()) {
            logger.log(Logger::Level::INFO, "Reached end of queue!");
            break;
        }

        const std::string &file = queue.at(queueIndex);

        PlayerActionResult result = player.load(file, true);

        if (result.result == PlayerActionEnum::PASS) {
            player.setVolume(volume.load());
            PlayerActionResult play = player.play();
            // set to 10 seconds till end (preload testing)
            // if (queueIndex == 0) {
            //     player.setVPos(player.getMaxVPos() - player.secondsToVPos(10));
            // }

            size_t maximumPos = player.getMaxVPos(); // this doesn't change - get it once!

            while (running.load()) {
                if (shouldPreload && player.getVPos() > (player.getMaxVPos() - player.secondsToVPos(5)) && (preloaded==-1 && queueIndex+1 < queue.size())) {
                    for (size_t i=queueIndex+1; i<queue.size(); i++) {
                        std::cout << "\r" << std::flush;
                        logger.log(Logger::Level::INFO, "Attempting preload of track: " + queue.at(i));
                        PlayerActionResult preload = player.load(queue.at(i), true, false, true);

                        if (preload) {
                            preloaded = i;
                            break;
                        } else if (preload.result == PlayerActionEnum::FAIL) {
                            logger.log(Logger::Level::INFO, "Could not preload track, skipping!");
                            continue;
                        }
                    }

                    // We need to preload, but the above loop was unable to locate any playable files.
                    // This almost always means the rest of the playlist is unplayable, and thus we've hit the end of the playlist.
                    // We should thus gracefully exit.
                    if (preloaded == -1) {
                        logger.log(Logger::Level::INFO, "No track was preloaded, assuming end of playlist.");
                        queueIndex = queue.size();
                    }
                }


                if (player.flags.trackFinished.load()) {
                    if (player.flags.trackAdvanced.load()) { // typical preload
                        player.flags.trackAdvanced.store(false);
                        player.flags.trackFinished.store(false);
                        maximumPos = player.getMaxVPos(); // until it does change >:)
                        queueIndex = preloaded;

                        std::cout << "\r" << std::flush;
                        logger.log(Logger::Level::INFO, "Next track (preload): " + queue.at(queueIndex));

                        preloaded = -1;
                    } else if (player.flags.trackPreloaded && player.flags.reconfigureNeeded.load()) {
                        // preload, but we need to manually call .play() again (reconfiguration)
                        player.flags.trackFinished.store(false);

                        queueIndex = preloaded;
                        preloaded = -1;
                        maximumPos = player.getMaxVPos(); // until it does change 2 >:)
                        std::cout << "\r" << std::flush;
                        logger.log(Logger::Level::INFO, "Next track (preload - reconfigure): " + queue.at(queueIndex));
                        player.play();
                    }

                    else { // track ended (no preload)
                        player.flags.trackFinished.store(false);
                        preloaded = -1;

                        break;
                    }
                }

                const size_t currentPos = player.getVPos();

                // TODO: find an efficent way to round up to 2nd decimal!

                {
                    std::lock_guard<std::mutex> lock(outputMutex);
                    const std::string status = std::to_string(player.vposToSeconds(player.getVPos())) +
                    "(" + std::to_string(currentPos) + ") " +
                    std::to_string((static_cast<double>(currentPos) / maximumPos) * 100) + "% | " +
                    std::to_string(player.getVolume()) + "% ";
                    std::cout << "\r" << status << std::to_string(action.load());
                    std::cout.flush();
                    std::this_thread::sleep_for(std::chrono::milliseconds(100));
                }

                // action checks
                switch (action.load()) {
                    case Action::VOLUP: {
                        volume.store(volume.load()+10);
                        player.setVolume(volume.load());
                        break;
                    }
                    case Action::VOLDOWN: {
                        volume.store(volume.load()-10);
                        player.setVolume(volume.load());
                        break;
                    }
                    case Action::PAUSE: {
                        player.pause();
                        break;
                    }
                    case Action::RESUME: {
                        player.resume();
                        break;
                    }
                    case Action::SKIP: {
                        if (preloaded == -1) {
                            player.flags.trackFinished.store(true);
                        } else {
                            player.setVPos(player.getMaxVPos());
                        }
                        break;
                    }
                    default: {}
                }
                action.store(Action::NONE);
            }

            std::cout << std::endl;
        } else {
            std::cout << "Failed to open file '" << file << "'" << ": " << result.getFriendly() << std::endl;
        }

        player.stop();
        queueIndex += 1;
    }
}

int main(int argc, char* argv[]) {
    signal(SIGINT, handleSignal);
    Logger logger("cli");

    Logger::setOutput(&std::cerr);

    bool shouldPreload = false;

    CmdParser cmd;
    std::deque<std::string> queue;

    // cmd.register_argument({"", "", ArgType::SWITCH});
    cmd.register_argument({"-h", "--help", ArgType::SWITCH});
    cmd.register_argument({"-p", "--play", ArgType::APPEND});
    cmd.register_argument({"-g", "--gapless", ArgType::SWITCH});
    cmd.register_argument({"-pd", "--playdir", ArgType::APPEND});
    cmd.register_argument({"-d", "--debug", ArgType::SWITCH});
    cmd.register_argument({"-v", "--volume", ArgType::VALUE});

    ParseResult parsed = cmd.parse_args(argc, argv);

    if (auto lst = parsed.get("--help"); !lst.empty()) {
        ArgResult &res = lst.at(0);

        if (auto val = std::get_if<bool>(&res.value)) {
            std::cout << res.arg.cswitch_long << " | " << *val << std::endl;
        }
    }

    if (auto lst = parsed.get("--gapless"); !lst.empty()) {
        ArgResult &res = lst.at(0);

        if (auto val = std::get_if<bool>(&res.value)) {
            shouldPreload = true;
        }
    }

    if (auto lst = parsed.get("--play"); !lst.empty()) {
        for (ArgResult &res : lst) {
            if (auto val = std::get_if<char*>(&res.value)) {
                queue.push_back(*val);
            }
        }

        // if (auto val = std::get_if<char*>(&res.value)) { // pass a reference to the value contained
        //     std::cout << "PLAY: " << *val << std::endl;
        //     file = *val; // we get a pointer back from get_if
        // }
    }

    if (auto lst = parsed.get("--playdir"); !lst.empty()) {
        for (ArgResult &res : lst) {
            if (auto val = std::get_if<char*>(&res.value)) {
                std::vector<std::string> temp; // filesystem returns the wrong order
                try {
                    for (const auto &entry : std::filesystem::recursive_directory_iterator(*val)) {
                        if (entry.is_directory()) {continue;} // skip directories
                        temp.push_back(entry.path());
                    }
                } catch (std::filesystem::filesystem_error) {
                    std::cerr << "No such directory: " << *val << std::endl;
                }
                std::sort(temp.begin(), temp.end()); // default sorting should preserve filename based order
                queue.insert(queue.end(), temp.begin(), temp.end());
            }
        }
    }

    if (auto lst = parsed.get("--volume"); !lst.empty()) {
        ArgResult &res = lst.at(0);

        if (auto val = std::get_if<char*>(&res.value)) {
            std::cout << *val << std::endl;
            try {
                volume = std::stoi(*val);
            } catch (std::invalid_argument e) {
                std::cerr << "Bad argument! : " << e.what() << " - '" << *val << "' is not a valid integer!" << std::endl;
            }
        }
    }

    if (auto lst = parsed.get("--debug"); !lst.empty()) {
        // no point in getting 'res', since we do nothing with the value...

        Logger::setVerbosity(Logger::Level::DEBUG);
        logger.log(Logger::Level::DEBUG, "DEBUG logging is ON!");
    } else {
        Logger::setVerbosity(Logger::Level::INFO);
    }

    if (!getenv("KOULOURI_ALLOW_ALSAWHINE")) {
        AlsaSilencer::supressAlsa();
    }

    if (queue.size() > 0) {
        std::thread tMainOut(main_outputThread, logger, queue, shouldPreload);
        std::thread tMainIn(main_inputThread);
        tMainOut.join();
        tMainIn.join();
        return 0;
    }

    // for (int i = 1; i < argc; ++i) {
    //     std::string arg = argv[i];
    //     std::cout << arg << std::endl;
    // }

    // auto st = ServerThread();
    // st.run();
    //
    //
    // std::cin.get();
    //
    // auto cdam = Daemon(Daemon::Mode::Client);
    //
    // Logger::g_log("koulouri_cli", Logger::Level::DEBUG, "Ready!");
    //
    //
    // cdam.send("CONN\n\n");
    // std::string response = cdam.receive().value_or("NONE");
    // std::cout << "server responded: " << escape_control_chars(response) << std::endl;
    // cdam.send("PLAY\n/home/exii/Music/STARSET/Starset - SILOS (pre-order)/Starset - SILOS - 03 SILOS.flac\n\n");
    // cdam.send("STAT\n\n");
    // cdam.send("SEEK\n1414320\n\n");
    //
    // // std::cout << sdam.receive().value_or("none") << std::endl;
    //
    // std::this_thread::sleep_for(std::chrono::seconds(3));
    //
    // st.stop();

    return 0;
}
