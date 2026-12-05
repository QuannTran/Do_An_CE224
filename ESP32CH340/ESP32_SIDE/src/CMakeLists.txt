idf_component_register(
    SRCS
        "main.cpp"
        "client_protocol.cpp"
        "dht22_sensor.cpp"
        "lm393_soil_sensor.cpp"
        "wifi_provisioning.cpp"
    INCLUDE_DIRS "." "../include"
)
