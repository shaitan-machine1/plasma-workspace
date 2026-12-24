add_subdirectory(plasma-autostart-list)

add_executable(plasma-s6-autostart s6-autostart.cpp autostart.cpp)
target_link_libraries(plasma-s6-autostart PRIVATE Qt::DBus KF6::KIOGui PlasmaAutostart)
install(TARGETS plasma-s6-autostart ${KDE_INSTALL_TARGETS_DEFAULT_ARGS})

set(plasma_session_SRCS
    main.cpp
    autostart.cpp
    startup.cpp
    sessiontrack.cpp
    signalhandler.cpp
)

ecm_qt_declare_logging_category(plasma_session_SRCS  HEADER debug.h IDENTIFIER PLASMA_SESSION CATEGORY_NAME org.kde.plasma.session
    DESCRIPTION "plasma session"
    EXPORT PLASMAWORKSPACE
)

qt_add_dbus_adaptor( plasma_session_SRCS org.kde.Startup.xml startup.h Startup)

qt_add_dbus_interface( plasma_session_SRCS ../../ksmserver/org.kde.KSMServerInterface.xml ksmserver_interface )

add_executable(plasma_session ${plasma_session_SRCS})

target_include_directories(plasma_session PRIVATE ${CMAKE_SOURCE_DIR}/startkde ${CMAKE_BINARY_DIR}/startkde)
target_link_libraries(plasma_session
    KF6::KIOCore
    KF6::KIOGui
    PlasmaAutostart
)

install(TARGETS plasma_session ${KDE_INSTALL_TARGETS_DEFAULT_ARGS})

